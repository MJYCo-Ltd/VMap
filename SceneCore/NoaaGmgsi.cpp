#include "ProductLimits.h"
#include "NoaaGmgsi.h"

#include <hdf5.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <vector>

namespace {
struct Handle {
    hid_t id = -1;
    herr_t (*close)(hid_t) = nullptr;
    Handle(hid_t value, herr_t (*closer)(hid_t)) : id(value), close(closer) {}
    ~Handle() { if (id >= 0) close(id); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    operator hid_t() const { return id; }
};
struct QuietErrors {
    H5E_auto2_t callback = nullptr;
    void* client = nullptr;
    QuietErrors() { H5Eget_auto2(H5E_DEFAULT, &callback, &client); H5Eset_auto2(H5E_DEFAULT, nullptr, nullptr); }
    ~QuietErrors() { H5Eset_auto2(H5E_DEFAULT, callback, client); }
};

// Only direct, internal datasets and built-in lossless filters are accepted.
hid_t dataset(hid_t file, const char* name, const std::vector<hsize_t>& shape,
              H5T_class_t kind, size_t bytes, size_t maximumChunkBytes = 16 * 1024 * 1024)
{
    H5L_info2_t link{};
    if (H5Lget_info2(file, name, &link, H5P_DEFAULT) < 0 || link.type != H5L_TYPE_HARD)
        return -1;
    Handle access(H5Pcreate(H5P_DATASET_ACCESS), H5Pclose);
    // The product stores each coordinate grid in one 59,988,000-byte chunk.
    // Read each grid once without retaining that chunk in the dataset cache.
    const size_t cacheBytes = maximumChunkBytes > 16 * 1024 * 1024 ? 0 : 32 * 1024 * 1024;
    if (access.id < 0 || H5Pset_chunk_cache(access, 521, cacheBytes, 0.75) < 0)
        return -1;
    hid_t result = H5Dopen2(file, name, access);
    if (result < 0) return -1;
    Handle space(H5Dget_space(result), H5Sclose);
    Handle type(H5Dget_type(result), H5Tclose);
    Handle creation(H5Dget_create_plist(result), H5Pclose);
    std::array<hsize_t, 3> dimensions{};
    bool valid = space.id >= 0 && type.id >= 0 && creation.id >= 0 &&
        H5Sget_simple_extent_ndims(space) == int(shape.size()) &&
        H5Sget_simple_extent_dims(space, dimensions.data(), nullptr) >= 0 &&
        std::equal(shape.begin(), shape.end(), dimensions.begin()) &&
        H5Tget_class(type) == kind && H5Tget_size(type) == bytes &&
        H5Pget_external_count(creation) == 0;
    const auto layout = H5Pget_layout(creation);
    valid = valid && (layout == H5D_CONTIGUOUS || layout == H5D_CHUNKED || layout == H5D_COMPACT);
    if (valid && layout == H5D_CHUNKED) {
        std::array<hsize_t, 3> chunks{};
        const int rank = H5Pget_chunk(creation, 3, chunks.data());
        size_t size = bytes;
        valid = rank == int(shape.size());
        for (int i = 0; valid && i < rank; ++i) {
            valid = chunks[i] > 0 && chunks[i] <= shape[i] && chunks[i] <= maximumChunkBytes / size;
            if (valid) size *= size_t(chunks[i]);
        }
    }
    const int filters = H5Pget_nfilters(creation);
    valid = valid && filters >= 0 && filters <= 3;
    for (int i = 0; valid && i < filters; ++i) {
        unsigned flags = 0;
        size_t count = 0;
        const auto filter = H5Pget_filter2(creation, unsigned(i), &flags, &count,
                                          nullptr, 0, nullptr, nullptr);
        valid = filter == H5Z_FILTER_DEFLATE || filter == H5Z_FILTER_SHUFFLE ||
                filter == H5Z_FILTER_FLETCHER32;
    }
    if (!valid) { H5Dclose(result); return -1; }
    return result;
}

bool readSlice(hid_t data, hid_t type, const hsize_t* start,
               const hsize_t* count, int rank, void* output)
{
    Handle source(H5Dget_space(data), H5Sclose);
    Handle target(H5Screate_simple(rank, count, nullptr), H5Sclose);
    return source.id >= 0 && target.id >= 0 &&
        H5Sselect_hyperslab(source, H5S_SELECT_SET, start, nullptr, count, nullptr) >= 0 &&
        H5Dread(data, type, target, source, H5P_DEFAULT, output) >= 0;
}
}

std::shared_ptr<const CloudWeather::Frame> DecodeNoaaGmgsi(
    const QByteArray& bytes, qint64 observedUtc, const std::atomic_bool& stopped)
{
    if (stopped.load() || bytes.size() < 512 || bytes.size() > ProductIoPolicy::GmgsiDecode)
        return {};
    QuietErrors quiet;
    const char* stage = "memory file";
    const auto decode = [&]() -> std::shared_ptr<const CloudWeather::Frame> {
        Handle access(H5Pcreate(H5P_FILE_ACCESS), H5Pclose);
        if (access.id < 0 || H5Pset_fapl_core(access, 64 * 1024, false) < 0 ||
            H5Pset_file_image(access, const_cast<char*>(bytes.constData()), size_t(bytes.size())) < 0)
            return {};
        Handle file(H5Fopen("vmap-gmgsi-memory", H5F_ACC_RDONLY, access), H5Fclose);
        if (file.id < 0) return {};
        constexpr int Rows = 3000, Columns = 4999;
        stage = "data or quality dataset";
        Handle data(dataset(file, "data", {1, Rows, Columns}, H5T_FLOAT, 4), H5Dclose);
        Handle quality(dataset(file, "dqf", {1, Rows, Columns}, H5T_INTEGER, 1), H5Dclose);
        if (data.id < 0 || quality.id < 0) return {};
        stage = "observation time";
        Handle time(dataset(file, "time", {1}, H5T_INTEGER, 4), H5Dclose);
        if (time.id < 0) return {};
        int timestamp = 0;
        if (H5Dread(time, H5T_NATIVE_INT, H5S_ALL, H5S_ALL, H5P_DEFAULT, &timestamp) < 0 ||
            observedUtc <= 0 || std::abs(qint64(timestamp) - observedUtc) > 600)
            return {};
        std::vector<float> lat(Rows), lon(Columns);
        const hsize_t origin[2]{0, 0}, latCount[2]{Rows, 1}, lonCount[2]{1, Columns};
        constexpr size_t CoordinateChunkBytes = size_t(Rows) * Columns * sizeof(float);
        stage = "latitude dataset or read";
        {
            Handle latitude(dataset(file, "lat", {Rows, Columns}, H5T_FLOAT, 4, CoordinateChunkBytes), H5Dclose);
            if (latitude.id < 0 || !readSlice(latitude, H5T_NATIVE_FLOAT, origin, latCount, 2, lat.data()))
                return {};
        }
        if (stopped.load()) return {};
        stage = "longitude dataset or read";
        {
            Handle longitude(dataset(file, "lon", {Rows, Columns}, H5T_FLOAT, 4, CoordinateChunkBytes), H5Dclose);
            if (longitude.id < 0 || !readSlice(longitude, H5T_NATIVE_FLOAT, origin, lonCount, 2, lon.data()))
                return {};
        }
        if (stopped.load()) return {};
        stage = "coordinate values";
        for (int y = 0; y < Rows; ++y)
            if (!std::isfinite(lat[y]) || lat[y] < -90 || lat[y] > 90 ||
                (y && lat[y] >= lat[y - 1])) return {};
        // Unwrap the actual coordinates, including the first column at +180.
        std::vector<double> x(Columns + 1);
        double previous = 0;
        for (int i = 0; i < Columns; ++i) {
            if (!std::isfinite(lon[i]) || lon[i] < -180 || lon[i] > 180) return {};
            double value = lon[i];
            if (i) { while (value < previous - 180) value += 360; }
            if (i && (value <= previous || value - previous > 0.2)) return {};
            x[i] = value;
            previous = value;
        }
        if (x[Columns - 1] - x[0] < 359 || x[Columns - 1] - x[0] > 360) return {};
        const double firstEdge = x[0] - (x[1] - x[0]) / 2;
        for (int i = Columns - 1; i > 0; --i) x[i] = (x[i - 1] + x[i]) / 2;
        x[0] = firstEdge;
        x[Columns] = firstEdge + 360;
        constexpr int W = CloudWeather::Width, H = CloudWeather::Height;
        std::vector<float> sum(W * H), validArea(W * H), totalArea(W * H);
        constexpr int Batch = 16;
        std::vector<float> values(Batch * Columns);
        std::vector<signed char> flags(Batch * Columns);
        stage = "data or quality read";
        for (int row = 0; row < Rows; row += Batch) {
            if (stopped.load()) return {};
            const int rows = std::min(Batch, Rows - row);
            const hsize_t start[3]{0, hsize_t(row), 0}, count[3]{1, hsize_t(rows), Columns};
            if (!readSlice(data, H5T_NATIVE_FLOAT, start, count, 3, values.data()) ||
                !readSlice(quality, H5T_NATIVE_SCHAR, start, count, 3, flags.data())) return {};
            for (int r = 0; r < rows; ++r) {
                const int sy = row + r;
                const double north = sy ? (lat[sy - 1] + lat[sy]) / 2.0 : lat[sy];
                const double south = sy + 1 < Rows ? (lat[sy] + lat[sy + 1]) / 2.0 : lat[sy];
                const double top = std::clamp((60 - north) * H / 120, 0.0, double(H));
                const double bottom = std::clamp((60 - south) * H / 120, 0.0, double(H));
                if (bottom <= top) continue;
                // The product is display grey, not Kelvin or physical cloud fraction.
                // A broad grey range retains thin/warm cloud structure without whitening
                // winter surfaces. The zonal 15th percentile adjusts the warm-end floor;
                // latitude gradually moves the nominal 82..210 range toward 120..222.
                std::array<int, 256> histogram{};
                int valid = 0;
                for (int col = 0; col < Columns; ++col) {
                    const int offset = r * Columns + col;
                    const float v = values[offset];
                    if (flags[offset] == 0 && std::isfinite(v) && v >= 0 && v <= 255) {
                        ++histogram[int(v)]; ++valid;
                    }
                }
                int baseline = 0, cumulative = 0;
                for (; baseline < 255; ++baseline) {
                    cumulative += histogram[baseline];
                    if (cumulative >= std::max(1, valid * 15 / 100)) break;
                }
                const double latitudeBlend = std::clamp((std::abs(double(lat[sy])) - 15) / 45, 0.0, 1.0);
                const double threshold = 82 + 30 * latitudeBlend +
                    std::clamp((baseline - 80) * 0.12, 0.0, 8.0);
                const double coldEnd = 210 + 12 * latitudeBlend;
                for (int col = 0; col < Columns; ++col) {
                    const int offset = r * Columns + col;
                    const float v = values[offset];
                    const bool good = flags[offset] == 0 && std::isfinite(v) && v >= 0 && v <= 255;
                    const double t = good ? std::clamp((v - threshold) / (coldEnd - threshold), 0.0, 1.0) : 0;
                    // Near-linear mid/high tones, with a gentle toe suppressing clear-sky noise.
                    const double strength = std::pow(t, 1.2);
                    const double left = (x[col] + 180) * W / 360;
                    const double right = (x[col + 1] + 180) * W / 360;
                    for (int py = int(std::floor(top)); py < int(std::ceil(bottom)); ++py) {
                        const double dy = std::min(bottom, py + 1.0) - std::max(top, double(py));
                        for (int px = int(std::floor(left)); px < int(std::ceil(right)); ++px) {
                            const double area = dy * (std::min(right, px + 1.0) - std::max(left, double(px)));
                            const int index = py * W + ((px % W + W) % W);
                            totalArea[index] += float(area);
                            if (good) { validArea[index] += float(area); sum[index] += float(area * strength); }
                        }
                    }
                }
            }
        }
        if (stopped.load()) return {};
        auto frame = std::make_shared<CloudWeather::Frame>();
        frame->observedUtc = timestamp;
        frame->cells.resize(W * H * 2);
        int usable = 0;
        for (int i = 0; i < W * H; ++i) {
            const float coverage = totalArea[i] > 0 ? validArea[i] / totalArea[i] : 0;
            frame->cells[2 * i] = char(validArea[i] > 0 ? std::lround(255 * sum[i] / validArea[i]) : 0);
            frame->cells[2 * i + 1] = char(std::lround(255 * std::clamp(coverage, 0.0f, 1.0f)));
            if (coverage > 0) ++usable;
        }
        stage = "no valid pixels";
        return usable ? frame : nullptr;
    };
    auto result = decode();
    if (!result && !stopped.load())
        std::fprintf(stderr, "Cloud weather: invalid or unsupported NOAA GMGSI observation (%s)\n", stage);
    return result;
}

#ifndef VMAP_MODELSUPPORT_H
#define VMAP_MODELSUPPORT_H

#include <vsg/all.h>
#include "RenderMetadata.h"
#include <QDebug>
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QProcess>
#include <QCryptographicHash>
#include <QDateTime>
#include <QElapsedTimer>
#include <QLockFile>
#include <QSaveFile>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

// Private model IO and instance material ownership. Geometry, images and pipelines
// remain immutable and shared; model container nodes and temporary uniforms do not.
namespace ModelSupport
{
// Metadata versions avoid retaining a successful decode after its source changes.
// The full canonical path, rather than a basename, owns every new disk conversion.
inline QString SourceIdentity(const QString& path)
{
    const QFileInfo info(path);
    QString canonical = info.canonicalFilePath();
    if(canonical.isEmpty()) canonical = info.absoluteFilePath();
#ifdef Q_OS_WIN
    canonical = canonical.toCaseFolded();
#endif
    return canonical + '\n' + QString::number(info.size()) + '\n' +
        QString::number(info.lastModified().toMSecsSinceEpoch());
}

inline QString ConvertedModelPath(const QString& source, const QString& executableDirectory)
{
    const auto digest = QCryptographicHash::hash(SourceIdentity(source).toUtf8(), QCryptographicHash::Sha256).toHex();
    return QDir(executableDirectory).filePath("Cache/models/v2/" + QString::fromLatin1(digest) + "/model.obj");
}

// Shared private implementation; callers supply the application directory so
// tests can exercise lookup without modifying the installed tools.
inline QString FindOsgConv(const QString& executableDirectory)
{
    const QDir directory(executableDirectory);
    const QStringList candidates{directory.filePath("osgconv.exe"),
        directory.filePath("tools/osgconv.exe"), qEnvironmentVariable("VMAP_OSGCONV")};
    for(const auto& candidate : candidates)
    {
        const QFileInfo info(candidate);
#ifdef Q_OS_WIN
        const QString path = QDir::fromNativeSeparators(candidate);
        const bool absolute = path.startsWith("//") ||
            (path.size() >= 3 && path[0].isLetter() && path[1] == ':' && path[2] == '/');
        if(!absolute) continue; // Qt may report C:tool.exe as absolute.
#endif
        if(info.isAbsolute() && info.isFile() && info.isExecutable()) return info.absoluteFilePath();
    }
    return {};
}

inline bool ConvertModelWithOsgConv(const QString& source, const QString& dest,
    const QString& executableDirectory, const std::atomic_bool* cancel = nullptr, int timeoutMs = 30000)
{
    if(cancel && cancel->load(std::memory_order_relaxed)) return false;
    const QString tool = FindOsgConv(executableDirectory);
    if(tool.isEmpty() || !QFileInfo(source).isFile()) return false;
    if(!QDir().mkpath(QFileInfo(dest).absolutePath())) return false;
    QElapsedTimer elapsed;
    elapsed.start();
    QLockFile lock(dest + ".lock");
    lock.setStaleLockTime(0);
    while(!lock.tryLock(50))
    {
        if(elapsed.elapsed() >= timeoutMs || (cancel && cancel->load(std::memory_order_relaxed))) return false;
    }
    if(cancel && cancel->load(std::memory_order_relaxed)) return false;
    const QByteArray identity = SourceIdentity(source).toUtf8();
    QFile::remove(dest + ".ready");
    QProcess process;
    process.start(tool, {source, dest});
    while(!process.waitForFinished(50))
    {
        if(process.state() == QProcess::NotRunning || elapsed.elapsed() >= timeoutMs ||
            (cancel && cancel->load(std::memory_order_relaxed)))
        {
            process.kill();
            process.waitForFinished(1000);
            QFile::remove(dest);
            return false;
        }
    }
    bool success = !(cancel && cancel->load(std::memory_order_relaxed)) &&
        process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0 && QFileInfo(dest).isFile();
    if(success)
    {
        QSaveFile ready(dest + ".ready");
        success = ready.open(QIODevice::WriteOnly) && ready.write(identity) == identity.size() && ready.commit();
    }
    if(!success) QFile::remove(dest);
    return success;
}

class SgiReader : public vsg::Inherit<vsg::ReaderWriter, SgiReader>
{
public:
    using vsg::ReaderWriter::read;
    vsg::ref_ptr<vsg::Object> read(const vsg::Path& filename, vsg::ref_ptr<const vsg::Options> options = {}) const override
    {
        const auto resolved = vsg::findFile(filename, options);
        if(!resolved) return {};
        const QFileInfo info(QString::fromStdString(resolved.string()));
        const auto extension = info.suffix().toLower();
        if(extension != "rgb" && extension != "rgba" && extension != "sgi" && extension != "bw") return {};
        const std::string key = SourceIdentity(info.absoluteFilePath()).toStdString();
        std::lock_guard<std::mutex> lock(m_mutex);
        if(auto found = m_images.find(key); found != m_images.end()) return found->second;
        QFile file(info.absoluteFilePath());
        if(!file.open(QIODevice::ReadOnly)) return {};
        if(file.size() < 512 || file.size() > 64LL * 1024 * 1024)
        {
            qWarning().noquote() << "SGI texture invalid file size:" << info.absoluteFilePath() << file.size();
            return {};
        }
        const QByteArray bytes = file.readAll();
        const auto* input = reinterpret_cast<const std::uint8_t*>(bytes.constData());
        const std::size_t size = static_cast<std::size_t>(bytes.size());
        const auto u16 = [](const std::uint8_t* p) { return (static_cast<unsigned>(p[0]) << 8) | p[1]; };
        const auto u32 = [](const std::uint8_t* p) {
            return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16)
                | (static_cast<std::uint32_t>(p[2]) << 8) | p[3];
        };
        const auto failed = [&]() -> vsg::ref_ptr<vsg::Object> {
            qWarning().noquote() << "SGI texture unsupported or damaged:" << info.absoluteFilePath();
            return {};
        };
        if(size < 512 || u16(input) != 474 || input[2] > 1 || input[3] != 1 || u32(input + 104) != 0) return failed();
        const unsigned width = u16(input + 6);
        const unsigned height = u16(input + 8);
        const unsigned channels = u16(input + 10);
        if(width == 0 || height == 0 || channels < 1 || channels > 4 ||
            static_cast<std::uint64_t>(width) * height > 16ULL * 1024 * 1024) return failed();
        const std::size_t rowCount = static_cast<std::size_t>(height) * channels;
        if(input[2] == 1 ? 512 + rowCount * 8 > size : 512 + rowCount * width > size) return failed();
        auto image = vsg::ubvec4Array2D::create(width, height);
        image->properties.format = VK_FORMAT_R8G8B8A8_SRGB;
        image->properties.origin = vsg::TOP_LEFT;
        image->properties.dataVariance = vsg::STATIC_DATA;
        for(auto& pixel : *image) pixel = vsg::ubvec4(0, 0, 0, 255);
        std::vector<std::uint8_t> row(width);
        for(unsigned channel = 0; channel < channels; ++channel)
        {
            for(unsigned y = 0; y < height; ++y)
            {
                const std::size_t index = static_cast<std::size_t>(channel) * height + y;
                if(input[2] == 0)
                {
                    std::copy_n(input + 512 + index * width, width, row.data());
                }
                else
                {
                    std::size_t cursor = u32(input + 512 + index * 4);
                    const std::size_t length = u32(input + 512 + rowCount * 4 + index * 4);
                    if(cursor > size || length > size - cursor) return failed();
                    const std::size_t end = cursor + length;
                    unsigned output = 0;
                    bool terminated = false;
                    while(cursor < end)
                    {
                        const unsigned code = input[cursor++];
                        const unsigned count = code & 0x7f;
                        if(count == 0) { terminated = true; break; }
                        if(count > width - output) return failed();
                        if(code & 0x80)
                        {
                            if(count > end - cursor) return failed();
                            std::copy_n(input + cursor, count, row.data() + output);
                            cursor += count;
                        }
                        else
                        {
                            if(cursor == end) return failed();
                            std::fill_n(row.data() + output, count, input[cursor++]);
                        }
                        output += count;
                    }
                    if(!terminated || output != width) return failed();
                }
                // SGI stores its bottom scanline first; match vsgXchange's top-left PNGs.
                for(unsigned x = 0; x < width; ++x)
                {
                    auto& pixel = (*image)(x, height - 1 - y);
                    if(channels <= 2 && channel == 0) pixel.r = pixel.g = pixel.b = row[x];
                    else pixel[channels == 2 ? 3 : channel] = row[x];
                }
            }
        }
        // Active prototypes retain their image refs; only idle reader reuse is bounded.
        if(m_images.size() >= 128) m_images.erase(m_images.begin());
        m_images.emplace(key, image);
        qInfo().noquote() << "SGI texture loaded:" << info.fileName() << width << "x" << height
            << "channels=" << channels << "R8G8B8A8_SRGB, top-left; unique cached=" << m_images.size();
        return image;
    }

private:
    mutable std::mutex m_mutex;
    mutable std::unordered_map<std::string, vsg::ref_ptr<vsg::Data>> m_images;
};

inline void ConfigureOptions(vsg::Options& options, const QString& modelDirectory)
{
    const auto reader = std::find_if(options.readerWriters.begin(), options.readerWriters.end(),
        [](const auto& rw) { return bool(rw.template cast<SgiReader>()); });
    if(reader == options.readerWriters.end())
        options.readerWriters.insert(options.readerWriters.begin(), SgiReader::create());
    options.paths.insert(options.paths.begin(), modelDirectory.toStdString());
    options.findFileCallback = [modelDirectory](const vsg::Path& filename, const vsg::Options* search) {
        auto plain = vsg::Options::create(*search);
        plain->findFileCallback = {};
        if(auto found = vsg::findFile(filename, plain)) return found;
        const QFileInfo missing(QString::fromStdString(filename.string()));
        QString local = modelDirectory + "/" + missing.fileName();
        if(QFileInfo::exists(local)) return vsg::Path(local.toStdString());
        // Historical OBJ/MTL files refer to missing absolute paths or PNG names.
        // Resolve only the same source basename; never substitute a different texture.
        if(missing.suffix().compare("png", Qt::CaseInsensitive) == 0)
        {
            local = modelDirectory + "/" + missing.completeBaseName() + ".rgb";
            if(QFileInfo::exists(local)) return vsg::Path(local.toStdString());
        }
        return vsg::Path{};
    };
}

class InstanceState : public vsg::Inherit<vsg::Object, InstanceState>
{
public:
    bool tinted{false};
    bool emissive{false};
    vsg::vec4 color;
};

class OriginalCommands : public vsg::Inherit<vsg::Object, OriginalCommands>
{
public:
    vsg::StateCommands commands;
    vsg::StateCommands tinted;
};

inline bool IsInstance(vsg::Node& node) { return node.getObject<InstanceState>(RenderMetadata::ModelInstance) != nullptr; }

inline vsg::ref_ptr<vsg::Node> Instantiate(vsg::ref_ptr<vsg::Node> source)
{
    if(!source) return {};
    struct Collect : vsg::Visitor
    {
        vsg::CopyOp copy;
        Collect() { copy.duplicate = vsg::ref_ptr<vsg::Duplicate>(new vsg::Duplicate); }
        void apply(vsg::Node& node) override
        {
            if(copy.duplicate->contains(&node)) return;
            copy.duplicate->insert(&node);
            node.traverse(*this);
        }
        void apply(vsg::StateGroup& group) override
        {
            if(copy.duplicate->contains(&group)) return;
            copy.duplicate->insert(&group);
            for(auto& child : group.children) child->accept(*this);
        }
        // StateCommand derives from Node, but some commands inherit Node::clone
        // and would be sliced into a plain Node, then cast to a null StateCommand.
        void apply(vsg::Command&) override {}
        // Draws and their buffers are read-only. Sharing also preserves VSG's private index type.
        void apply(vsg::VertexIndexDraw&) override {}
        void apply(vsg::VertexDraw&) override {}
    } collect;
    source->accept(collect);
    auto instance = collect.copy(source);
    for(const auto& item : collect.copy.duplicate->duplicates)
    {
        if(!item.second || item.second.get() == item.first || item.second->type_info() != item.first->type_info())
        {
            qWarning() << "Model instance could not isolate node type:" << item.first->className();
            return {};
        }
    }
    auto root = vsg::Group::create();
    root->setObject(RenderMetadata::ModelInstance, InstanceState::create());
    root->addChild(instance);
    return root;
}

inline vsg::ref_ptr<vsg::DescriptorSet> TintedSet(vsg::ref_ptr<vsg::DescriptorSet> source,
    const vsg::vec4& tint, bool emissive)
{
    auto descriptors = source->descriptors;
    bool changed = false;
    for(auto& descriptor : descriptors)
    {
        auto buffer = descriptor.cast<vsg::DescriptorBuffer>();
        if(!buffer) continue;
        auto infos = buffer->bufferInfoList;
        bool bufferChanged = false;
        for(auto& info : infos)
        {
            if(!info || !info->data) continue;
            vsg::ref_ptr<vsg::Data> material;
            if(auto pbr = info->data.cast<vsg::PbrMaterialValue>())
            {
                auto copy = vsg::PbrMaterialValue::create(pbr->value());
                for(int channel = 0; channel < 3; ++channel)
                {
                    copy->value().baseColorFactor[channel] *= tint[channel];
                    if(emissive) copy->value().emissiveFactor[channel] += tint[channel] * 0.65f;
                }
                material = copy;
            }
            else if(auto phong = info->data.cast<vsg::PhongMaterialValue>())
            {
                auto copy = vsg::PhongMaterialValue::create(phong->value());
                for(int channel = 0; channel < 3; ++channel)
                {
                    copy->value().diffuse[channel] *= tint[channel];
                    if(emissive) copy->value().emissive[channel] += tint[channel] * 0.65f;
                }
                material = copy;
            }
            if(material)
            {
                info = vsg::BufferInfo::create(material);
                bufferChanged = true;
            }
        }
        if(bufferChanged)
        {
            descriptor = vsg::DescriptorBuffer::create(infos, buffer->dstBinding, buffer->dstArrayElement, buffer->descriptorType);
            changed = true;
        }
    }
    return changed ? vsg::DescriptorSet::create(source->setLayout, descriptors) : source;
}

inline bool Tint(vsg::Node& root, const vsg::vec4& color, bool emissive)
{
    auto* state = root.getObject<InstanceState>(RenderMetadata::ModelInstance);
    if(!state) return false;
    struct TintMaterials : vsg::Visitor
    {
        vsg::vec4 color;
        bool emissive;
        bool sameColor;
        bool changed{false};
        TintMaterials(const vsg::vec4& c, bool e, bool same) : color(c), emissive(e), sameColor(same) {}
        void apply(vsg::Node& node) override { node.traverse(*this); }
        void apply(vsg::StateGroup& group) override
        {
            auto* original = group.getObject<OriginalCommands>(RenderMetadata::ModelOriginalMaterial);
            if(!original)
            {
                auto saved = OriginalCommands::create();
                saved->commands = group.stateCommands;
                group.setObject(RenderMetadata::ModelOriginalMaterial, saved);
                original = saved;
            }
            if(sameColor && group.stateCommands == original->tinted)
            {
                group.traverse(*this);
                return;
            }
            // Restore only the source descriptor bindings before retinting. Keep
            // current pipelines, including any independent always-on-top state.
            for(std::size_t i = 0; i < group.stateCommands.size(); ++i)
            {
                auto& command = group.stateCommands[i];
                auto source = i < original->commands.size() ? original->commands[i] : command;
                if(auto bind = source.cast<vsg::BindDescriptorSet>())
                {
                    auto set = TintedSet(bind->descriptorSet, color, emissive);
                    if(set != bind->descriptorSet)
                    {
                        auto copy = vsg::BindDescriptorSet::create(*bind);
                        copy->descriptorSet = set;
                        command = copy;
                    }
                }
                else if(auto binds = source.cast<vsg::BindDescriptorSets>())
                {
                    auto copy = vsg::BindDescriptorSets::create(*binds);
                    for(auto& set : copy->descriptorSets) set = TintedSet(set, color, emissive);
                    command = copy;
                }
            }
            original->tinted = group.stateCommands;
            changed = true;
            group.traverse(*this);
        }
    } visitor(color, emissive, state->tinted && state->color == color && state->emissive == emissive);
    root.accept(visitor);
    state->color = color;
    state->emissive = emissive;
    state->tinted = true;
    return visitor.changed;
}

inline bool Restore(vsg::Node* root)
{
    if(!root) return false;
    struct RestoreMaterials : vsg::Visitor
    {
        bool changed{false};
        void apply(vsg::Node& node) override
        {
            if(auto* state = node.getObject<InstanceState>(RenderMetadata::ModelInstance)) state->tinted = false;
            node.traverse(*this);
        }
        void apply(vsg::StateGroup& group) override
        {
            if(auto* original = group.getObject<OriginalCommands>(RenderMetadata::ModelOriginalMaterial))
            {
                for(std::size_t i = 0; i < group.stateCommands.size() && i < original->commands.size(); ++i)
                {
                    const auto& source = original->commands[i];
                    if(source->cast<vsg::BindDescriptorSet>() || source->cast<vsg::BindDescriptorSets>())
                        group.stateCommands[i] = source;
                }
                group.removeObject(RenderMetadata::ModelOriginalMaterial);
                changed = true;
            }
            group.traverse(*this);
        }
    } visitor;
    root->accept(visitor);
    return visitor.changed;
}

inline void LogMaterials(vsg::Node& root, const QString& requested, const QString& loaded)
{
    struct Materials : vsg::Visitor
    {
        std::unordered_set<const vsg::Data*> pbr, phong, images;
        std::size_t textureBindings{0};
        float minMetal{1.0f}, maxMetal{0.0f}, minRough{1.0f}, maxRough{0.0f};
        vsg::vec4 firstBase, firstEmission;
        void apply(vsg::Object& object) override { object.traverse(*this); }
        void apply(vsg::DescriptorBuffer& buffer) override
        {
            for(const auto& info : buffer.bufferInfoList)
            {
                if(!info || !info->data) continue;
                if(auto value = info->data.cast<vsg::PbrMaterialValue>(); value && pbr.insert(value).second)
                {
                    const auto& m = value->value();
                    minMetal = std::min(minMetal, m.metallicFactor); maxMetal = std::max(maxMetal, m.metallicFactor);
                    minRough = std::min(minRough, m.roughnessFactor); maxRough = std::max(maxRough, m.roughnessFactor);
                    if(pbr.size() == 1) { firstBase = m.baseColorFactor; firstEmission = m.emissiveFactor; }
                }
                else if(info->data->cast<vsg::PhongMaterialValue>()) phong.insert(info->data);
            }
        }
        void apply(vsg::DescriptorImage& descriptor) override
        {
            for(const auto& info : descriptor.imageInfoList)
            {
                if(!info || !info->imageView || !info->imageView->image || !info->imageView->image->data) continue;
                ++textureBindings;
                images.insert(info->imageView->image->data);
            }
        }
    } visitor;
    root.accept(visitor);
    qInfo().noquote() << "Model material source:" << requested << "->" << loaded << "PBR=" << visitor.pbr.size()
        << "Phong=" << visitor.phong.size() << "texture bindings=" << visitor.textureBindings
        << "unique images=" << visitor.images.size() << "metal range=" << visitor.minMetal << visitor.maxMetal
        << "roughness range=" << visitor.minRough << visitor.maxRough
        << "first base RGBA=" << visitor.firstBase.r << visitor.firstBase.g << visitor.firstBase.b << visitor.firstBase.a
        << "first emission RGB=" << visitor.firstEmission.r << visitor.firstEmission.g << visitor.firstEmission.b;
}
}

#endif

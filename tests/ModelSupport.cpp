#include "ModelSupport.h"
#include "ModelIbl.h"
#include <QCoreApplication>
#include <QTemporaryDir>
#include <QTextStream>
#include <cmath>
#include <iostream>

namespace
{
void U16(QByteArray& bytes, int offset, unsigned value)
{
    bytes[offset] = static_cast<char>(value >> 8);
    bytes[offset + 1] = static_cast<char>(value);
}

void U32(QByteArray& bytes, int offset, unsigned value)
{
    for(int i = 0; i < 4; ++i) bytes[offset + i] = static_cast<char>(value >> (24 - i * 8));
}

QByteArray SgiFixture(bool rle)
{
    // Two-by-two RGBA; SGI planes and rows are ordered from the bottom.
    const unsigned pixels[4][4] = {{90,100,110,120}, {130,140,150,160}, {10,20,30,40}, {50,60,70,80}};
    QByteArray bytes(rle ? 608 : 528, '\0');
    U16(bytes, 0, 474);
    bytes[2] = rle ? 1 : 0;
    bytes[3] = 1;
    U16(bytes, 4, 3); U16(bytes, 6, 2); U16(bytes, 8, 2); U16(bytes, 10, 4);
    for(int channel = 0; channel < 4; ++channel)
    {
        for(int row = 0; row < 2; ++row)
        {
            const int index = channel * 2 + row;
            int offset = rle ? 576 + index * 4 : 512 + index * 2;
            if(rle)
            {
                U32(bytes, 512 + index * 4, offset);
                U32(bytes, 544 + index * 4, 4);
                bytes[offset++] = static_cast<char>(0x82);
            }
            bytes[offset++] = static_cast<char>(pixels[row * 2][channel]);
            bytes[offset] = static_cast<char>(pixels[row * 2 + 1][channel]);
        }
    }
    return bytes;
}

bool Save(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

bool Check(bool condition, const char* description)
{
    if(!condition) std::cerr << "FAIL: " << description << '\n';
    return condition;
}

bool CheckConversion()
{
    struct Environment
    {
        bool set = qEnvironmentVariableIsSet("VMAP_OSGCONV");
        QByteArray value = qgetenv("VMAP_OSGCONV");
        ~Environment()
        {
            if(set) qputenv("VMAP_OSGCONV", value);
            else qunsetenv("VMAP_OSGCONV");
        }
    } environment;
    const QString realTool = QString::fromLocal8Bit(environment.value);
    QTemporaryDir directory;
    if(!Check(directory.isValid(), "conversion temporary directory")) return false;
    const QString root = directory.path();
    const QString bundled = directory.filePath("osgconv.exe");
    const QString tools = directory.filePath("tools/osgconv.exe");
    const QString external = directory.filePath("external tool/osgconv.exe");
    if(!Check(QDir().mkpath(QFileInfo(tools).absolutePath()) &&
        QDir().mkpath(QFileInfo(external).absolutePath()), "tool fixture directories")) return false;
    qunsetenv("VMAP_OSGCONV");
    if(!Check(ModelSupport::FindOsgConv(root).isEmpty(), "no tool without PATH fallback")) return false;
    const QString source = directory.filePath("source model.osgt");
    const QString dest = directory.filePath("output model.obj");
    if(!Check(Save(source, "unused") && !ModelSupport::ConvertModelWithOsgConv(source, dest, root) &&
        !QFileInfo::exists(dest), "conversion without tool fails without output")) return false;
    for(const QString& invalid : QStringList{"osgconv.exe", "tools/osgconv.exe", "C:osgconv.exe",
        directory.filePath("missing.exe"), root})
    {
        qputenv("VMAP_OSGCONV", invalid.toLocal8Bit());
        if(!Check(ModelSupport::FindOsgConv(root).isEmpty(), "reject relative, missing and directory tool paths")) return false;
    }
    // Empty executable fixtures test only discovery; they are never launched.
    for(const auto& fixture : {external, tools, bundled})
    {
        if(!Check(Save(fixture, {}) && QFile::setPermissions(fixture,
            QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner), "tool lookup fixture")) return false;
    }
#ifdef Q_OS_WIN
    {
        struct CurrentDirectory
        {
            QString previous = QDir::currentPath();
            ~CurrentDirectory() { QDir::setCurrent(previous); }
        } currentDirectory;
        const QString externalDirectory = QFileInfo(external).absolutePath();
        if(!Check(QDir::setCurrent(externalDirectory), "set drive-relative tool fixture directory")) return false;
        const QString driveRelative = externalDirectory.left(2) + "osgconv.exe";
        const QString emptyApplicationDirectory = directory.filePath("empty application");
        if(!Check(QDir().mkpath(emptyApplicationDirectory) && QFileInfo(driveRelative).isFile(),
            "drive-relative executable fixture actually exists")) return false;
        qputenv("VMAP_OSGCONV", driveRelative.toLocal8Bit());
        if(!Check(ModelSupport::FindOsgConv(emptyApplicationDirectory).isEmpty(),
            "reject existing drive-relative executable")) return false;
    }
#endif
    qputenv("VMAP_OSGCONV", external.toLocal8Bit());
    if(!Check(ModelSupport::FindOsgConv(root) == bundled, "application tool has highest priority")) return false;
    if(!Check(QFile::remove(bundled) && ModelSupport::FindOsgConv(root) == tools,
        "tools subdirectory precedes environment")) return false;
    if(!Check(QFile::remove(tools) && ModelSupport::FindOsgConv(root) == external,
        "absolute environment tool with spaces")) return false;

    if(realTool.isEmpty())
    {
        std::cout << "ModelSupport: real osgconv conversion not requested (set VMAP_OSGCONV to enable)\n";
        return true;
    }
    qputenv("VMAP_OSGCONV", environment.value);
    if(!Check(!ModelSupport::FindOsgConv(root).isEmpty() &&
        ModelSupport::FindOsgConv(root) == QFileInfo(realTool).absoluteFilePath(),
        "explicit integration tool must be an absolute executable file")) return false;
    const QByteArray triangle = R"(#Ascii Scene
#Version 202
#Generator OpenSceneGraph 3.7.0
osg::Geode {
  UniqueID 1
  Drawables 1 {
    osg::Geometry {
      UniqueID 2
      PrimitiveSetList 1 {
        osg::DrawElementsUShort {
          UniqueID 3
          Mode TRIANGLES
          vector 3 { 0 1 2 }
        }
      }
      VertexArray TRUE {
        osg::Vec3Array {
          UniqueID 4
          Binding BIND_PER_VERTEX
          vector 3 {
            0 0 0
            1 0 0
            0 0 1
          }
        }
      }
    }
  }
}
)";
    if(!Check(Save(source, triangle) && ModelSupport::ConvertModelWithOsgConv(source, dest, root),
        "real osgconv converts temporary triangle using paths with spaces")) return false;
    QFile obj(dest);
    if(!Check(obj.open(QIODevice::ReadOnly), "open converted OBJ")) return false;
    QTextStream input(&obj);
    int vertices = 0, faces = 0;
    while(!input.atEnd())
    {
        const auto fields = input.readLine().simplified().split(' ');
        if(fields.front() == "v")
        {
            if(!Check(fields.size() >= 4, "OBJ vertex coordinates")) return false;
            for(int i = 1; i <= 3; ++i)
            {
                bool valid = false;
                const double value = fields[i].toDouble(&valid);
                if(!Check(valid && std::isfinite(value), "OBJ finite vertex coordinates")) return false;
            }
            ++vertices;
        }
        else if(fields.front() == "f")
        {
            if(!Check(fields.size() >= 4, "OBJ triangle face")) return false;
            for(int i = 1; i < fields.size(); ++i)
            {
                bool valid = false;
                const int index = fields[i].section('/', 0, 0).toInt(&valid);
                if(!Check(valid && index != 0 && std::abs(index) <= vertices, "OBJ face references valid vertices")) return false;
            }
            ++faces;
        }
    }
    if(!Check(vertices >= 3 && faces >= 1, "converted OBJ contains vertices and faces")) return false;
    std::cout << "ModelSupport: real osgconv OSGT -> OBJ conversion PASS (vertices="
        << vertices << ", faces=" << faces << ")\n";
    return true;
}

struct Inspect : vsg::Visitor
{
    vsg::ref_ptr<vsg::PbrMaterialValue> material;
    vsg::ref_ptr<vsg::DescriptorImage> image;
    vsg::ref_ptr<vsg::VertexIndexDraw> draw;
    void apply(vsg::Object& object) override { object.traverse(*this); }
    void apply(vsg::BindGraphicsPipeline&) override {} // No GPU pipeline is needed by these material checks.
    void apply(vsg::DescriptorBuffer& buffer) override
    {
        for(const auto& info : buffer.bufferInfoList)
            if(info && info->data && info->data->cast<vsg::PbrMaterialValue>()) material = info->data.cast<vsg::PbrMaterialValue>();
    }
    void apply(vsg::DescriptorImage& descriptor) override { image = &descriptor; }
    void apply(vsg::VertexIndexDraw& value) override { draw = &value; }
};

bool Same(const vsg::PbrMaterial& a, const vsg::PbrMaterial& b)
{
    return a.baseColorFactor == b.baseColorFactor && a.emissiveFactor == b.emissiveFactor &&
        a.diffuseFactor == b.diffuseFactor && a.specularFactor == b.specularFactor &&
        a.metallicFactor == b.metallicFactor && a.roughnessFactor == b.roughnessFactor &&
        a.alphaMask == b.alphaMask && a.alphaMaskCutoff == b.alphaMaskCutoff;
}
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    if(!CheckConversion()) return 1;
    QTemporaryDir directory;
    if(!Check(directory.isValid(), "temporary directory")) return 1;
    auto reader = ModelSupport::SgiReader::create();
    for(bool rle : {false, true})
    {
        const QString path = directory.filePath(rle ? "rle.rgb" : "raw.rgb");
        if(!Check(Save(path, SgiFixture(rle)), "write SGI fixture")) return 1;
        auto data = reader->read(vsg::Path(path.toStdString())).cast<vsg::ubvec4Array2D>();
        if(!Check(data && data->properties.format == VK_FORMAT_R8G8B8A8_SRGB && data->properties.origin == vsg::TOP_LEFT,
            "SGI format and origin")) return 1;
        if(!Check((*data)(0,0) == vsg::ubvec4(10,20,30,40) && (*data)(1,0) == vsg::ubvec4(50,60,70,80) &&
            (*data)(0,1) == vsg::ubvec4(90,100,110,120) && (*data)(1,1) == vsg::ubvec4(130,140,150,160),
            "SGI raw/RLE RGBA and vertical orientation")) return 1;
    }
    auto bad = SgiFixture(true);
    U32(bad, 512, 10000);
    const QString badOffset = directory.filePath("bad-offset.rgb");
    if(!Check(Save(badOffset, bad) && !reader->read(vsg::Path(badOffset.toStdString())), "reject out-of-file RLE row")) return 1;
    bad = SgiFixture(true);
    bad[576] = static_cast<char>(0x83);
    const QString badRun = directory.filePath("bad-run.rgb");
    if(!Check(Save(badRun, bad) && !reader->read(vsg::Path(badRun.toStdString())), "reject overlong RLE run")) return 1;
    bad = SgiFixture(false);
    U16(bad, 6, 65535); U16(bad, 8, 65535);
    const QString badSize = directory.filePath("bad-size.rgb");
    if(!Check(Save(badSize, bad) && !reader->read(vsg::Path(badSize.toStdString())), "reject excessive pixel allocation")) return 1;

    auto options = vsg::Options::create();
    ModelSupport::ConfigureOptions(*options, directory.path());
    auto relocated = vsg::read_cast<vsg::Data>("E:/obsolete/location/raw.png", options);
    if(!Check(relocated && relocated->width() == 2, "historical PNG path resolves same-basename SGI")) return 1;

    auto material = vsg::PbrMaterialValue::create();
    auto& m = material->value();
    m.baseColorFactor = vsg::vec4(0.3f,0.6f,0.8f,0.4f);
    m.emissiveFactor = vsg::vec4(0.12f,0.24f,0.36f,1.0f);
    m.metallicFactor = 0.83f; m.roughnessFactor = 0.27f;
    m.alphaMask = 0.0f; m.alphaMaskCutoff = 0.37f;
    const auto original = m;
    auto texture = vsg::ubvec4Array2D::create(1,1);
    (*texture)(0,0) = vsg::ubvec4(13,27,41,255);
    auto image = vsg::DescriptorImage::create(vsg::Sampler::create(), texture, 0);
    auto descriptorLayout = vsg::DescriptorSetLayout::create(vsg::DescriptorSetLayoutBindings{
        {0,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr},
        {10,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr}});
    auto layout = vsg::PipelineLayout::create(vsg::DescriptorSetLayouts{vsg::DescriptorSetLayout::create(), descriptorLayout},
        vsg::PushConstantRanges{});
    auto prototype = vsg::StateGroup::create();
    // These commands inherit Node::clone in this VSG release. They must remain
    // shared, valid StateCommands when only the model's container nodes are cloned.
    auto pipeline = vsg::GraphicsPipeline::create(layout, vsg::createPhysicsBasedRenderingShaderSet()->stages,
        vsg::GraphicsPipelineStates{});
    auto pipelineBinding = vsg::BindGraphicsPipeline::create(pipeline);
    auto viewBinding = vsg::BindViewDescriptorSets::create(VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0);
    prototype->add(pipelineBinding);
    prototype->add(viewBinding);
    prototype->add(vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 1,
        vsg::DescriptorSet::create(descriptorLayout, vsg::Descriptors{image, vsg::DescriptorBuffer::create(material,10)})));
    auto colors = vsg::vec4Array::create(1, vsg::vec4(0.2f,0.4f,0.6f,1.0f));
    auto draw = vsg::VertexIndexDraw::create();
    draw->assignArrays({colors});
    draw->assignIndices(vsg::uintArray::create(3, 0));
    prototype->addChild(draw);
    auto a = ModelSupport::Instantiate(prototype);
    auto b = ModelSupport::Instantiate(prototype);
    if(!Check(a && b, "instantiate two model copies")) return 1;
    auto instanceStates = a.cast<vsg::Group>()->children.front().cast<vsg::StateGroup>();
    if(!Check(instanceStates && instanceStates != prototype && instanceStates->stateCommands.size() == 3 &&
        instanceStates->stateCommands[0] == pipelineBinding && instanceStates->stateCommands[1] == viewBinding &&
        instanceStates->stateCommands[2], "retain immutable no-clone pipeline/view commands without null entries")) return 1;
    // Exercise descriptor ownership independently of the real-GPU screenshot tests.
    vsg::DescriptorSetLayoutBindings bindings;
    for(uint32_t i=0; i<5; ++i)
        bindings.push_back({i,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr});
    bindings.push_back({5,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr});
    auto envLayout = vsg::DescriptorSetLayout::create(bindings);
    auto envA = vsg::DescriptorSet::create(envLayout, vsg::Descriptors{});
    auto envB = vsg::DescriptorSet::create(envLayout, vsg::Descriptors{});
    auto fallback = vsg::StateGroup::create();
    fallback->add(vsg::BindGraphicsPipeline::create(vsg::GraphicsPipeline::create(layout,
        vsg::createFlatShadedShaderSet()->stages, vsg::GraphicsPipelineStates{})));
    const auto unmodified = fallback->stateCommands;
    if(!Check(!ModelIbl::Bind(*fallback, envA) && fallback->stateCommands == unmodified &&
        !ModelIbl::Bind(*a, vsg::DescriptorSet::create(descriptorLayout, vsg::Descriptors{})) &&
        instanceStates->stateCommands[0] == pipelineBinding, "non-PBR shader or incorrect environment layout keeps original pipeline")) return 1;
    const auto hasEnvironment = [](vsg::StateGroup& group, const vsg::DescriptorSet* expected)
    {
        if(group.stateCommands.size() != 4) return false;
        auto command = group.stateCommands[3].cast<vsg::BindDescriptorSet>();
        auto graphics = group.stateCommands[0].cast<vsg::BindGraphicsPipeline>();
        return command && command->firstSet == 2 && command->descriptorSet.get() == expected &&
            graphics && graphics->pipeline && graphics->pipeline->layout == command->layout;
    };
    auto otherStates = b.cast<vsg::Group>()->children.front().cast<vsg::StateGroup>();
    if(!Check(ModelIbl::Bind(*a, envA) && ModelIbl::Bind(*a, envA) && ModelIbl::Bind(*b, envB) &&
        hasEnvironment(*instanceStates, envA) && hasEnvironment(*otherStates, envB) &&
        prototype->stateCommands.size() == 3 && pipeline->layout == layout && layout->setLayouts.size() == 2,
        "binding twice is idempotent and two views keep separate environment descriptors")) return 1;
    ModelSupport::Tint(*a, {1.0f,0.2f,0.3f,0.1f}, true);
    Inspect first, second;
    a->accept(first); b->accept(second);
    if(!Check(first.material && second.material && first.material != material && second.material == material && Same(m,original),
        "tint never mutates prototype or other instance")) return 1;
    const auto& tinted = first.material->value();
    if(!Check(tinted.metallicFactor == original.metallicFactor && tinted.roughnessFactor == original.roughnessFactor &&
        tinted.baseColorFactor.a == original.baseColorFactor.a && tinted.alphaMask == original.alphaMask &&
        tinted.alphaMaskCutoff == original.alphaMaskCutoff && tinted.emissiveFactor.r > original.emissiveFactor.r &&
        first.image == image && first.draw == draw && draw->indices->data->cast<vsg::uintArray>() &&
        (*colors)[0] == vsg::vec4(0.2f,0.4f,0.6f,1.0f), "retain PBR properties, textures, colors and shared index type")) return 1;
    ModelSupport::Tint(*a, {0.1f,0.2f,1.0f,1.0f}, true);
    Inspect retinted;
    a->accept(retinted);
    if(!Check(std::abs(retinted.material->value().emissiveFactor.r - (original.emissiveFactor.r + 0.065f)) < 1.0e-6f,
        "retint derives from original emission without accumulation")) return 1;
    ModelSupport::Tint(*b, {0.2f,1.0f,0.3f,1.0f}, true);
    auto wrapper = vsg::Group::create();
    wrapper->addChild(a);
    if(!Check(ModelSupport::Restore(wrapper), "restore through enclosing location-like group")) return 1;
    Inspect restored, stillTinted;
    a->accept(restored); b->accept(stillTinted);
    if(!Check(restored.material == material && Same(restored.material->value(),original) && Same(m,original) &&
        stillTinted.material != material, "restore one instance exactly while another stays highlighted")) return 1;
    ModelSupport::Restore(b);
    Inspect final;
    b->accept(final);
    if(!Check(final.material == material && Same(final.material->value(),original), "restore second original PBR material")) return 1;
    if(!Check(hasEnvironment(*instanceStates, envA) && hasEnvironment(*otherStates, envB),
        "tint and restore preserve each view's environment")) return 1;
    std::cout << "ModelSupport: SGI raw/RLE, bounds, path relocation, IBL isolation/fallback, instance tint/restore PASS\n";
    return 0;
}

#include "versionmeta.h"

#include "i18n.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <QSysInfo>

namespace mcmeta {

QString platformName()
{
#if defined(Q_OS_WIN)
    return QStringLiteral("windows");
#elif defined(Q_OS_MACOS)
    return QStringLiteral("osx");
#else
    return QStringLiteral("linux");
#endif
}

QString architecture(QString value)
{
    value = value.toLower();
    if (value == "amd64" || value == "x64") return "x86_64";
    if (value == "aarch64") return "arm64";
    return value;
}

QString nativeArchitecture()
{
    return architecture(QSysInfo::currentCpuArchitecture());
}

namespace {

enum class ByteOrder { Little, Big };

quint16 read16(const QByteArray &bytes, int offset, ByteOrder order)
{
    if (offset < 0 || offset + 2 > bytes.size()) return 0;
    const auto first = static_cast<quint8>(bytes.at(offset));
    const auto second = static_cast<quint8>(bytes.at(offset + 1));
    return order == ByteOrder::Little ? quint16(first | (second << 8))
                                      : quint16((first << 8) | second);
}

quint32 read32(const QByteArray &bytes, int offset, ByteOrder order)
{
    if (offset < 0 || offset + 4 > bytes.size()) return 0;
    const auto first = static_cast<quint32>(static_cast<quint8>(bytes.at(offset)));
    const auto second = static_cast<quint32>(static_cast<quint8>(bytes.at(offset + 1)));
    const auto third = static_cast<quint32>(static_cast<quint8>(bytes.at(offset + 2)));
    const auto fourth = static_cast<quint32>(static_cast<quint8>(bytes.at(offset + 3)));
    if (order == ByteOrder::Little)
        return first | (second << 8) | (third << 16) | (fourth << 24);
    return (first << 24) | (second << 16) | (third << 8) | fourth;
}

// 把 ELF / PE / Mach-O 的机器标识映射到与 release 相同的架构名称。
QString architectureName(quint32 machine)
{
    switch (machine) {
    case 0x3e:       // ELF EM_X86_64
    case 0x8664:     // PE IMAGE_FILE_MACHINE_AMD64
    case 0x01000007: // Mach-O CPU_TYPE_X86_64
        return QStringLiteral("x86_64");
    case 0xb7:       // ELF EM_AARCH64
    case 0xaa64:     // PE IMAGE_FILE_MACHINE_ARM64
    case 0x0100000c: // Mach-O CPU_TYPE_ARM64
        return QStringLiteral("arm64");
    case 0x03:       // ELF EM_386
    case 0x14c:      // PE IMAGE_FILE_MACHINE_I386
    case 0x00000007: // Mach-O CPU_TYPE_X86
        return QStringLiteral("x86");
    case 0x28:       // ELF EM_ARM
    case 0x1c4:      // PE IMAGE_FILE_MACHINE_ARM
    case 0x0000000c: // Mach-O CPU_TYPE_ARM
        return QStringLiteral("arm");
    default:
        return {};
    }
}

QString architectureFromHeader(const QByteArray &header)
{
    // ELF：e_ident 的 EI_DATA 决定字节序，e_machine 在偏移 18。
    if (header.size() >= 20 && static_cast<quint8>(header.at(0)) == 0x7f
        && header.at(1) == 'E' && header.at(2) == 'L' && header.at(3) == 'F') {
        const auto order = static_cast<quint8>(header.at(5)) == 2 ? ByteOrder::Big
                                                                  : ByteOrder::Little;
        return architectureName(read16(header, 18, order));
    }
    // PE：DOS 头 0x3c 处是 PE 头偏移，PE 签名后紧跟 Machine。
    if (header.size() >= 64 && header.at(0) == 'M' && header.at(1) == 'Z') {
        const auto peOffset = static_cast<int>(read32(header, 0x3c, ByteOrder::Little));
        if (peOffset > 0 && peOffset + 6 <= header.size() && header.at(peOffset) == 'P'
            && header.at(peOffset + 1) == 'E' && header.at(peOffset + 2) == '\0'
            && header.at(peOffset + 3) == '\0')
            return architectureName(read16(header, peOffset + 4, ByteOrder::Little));
        return {};
    }
    if (header.size() < 8) return {};
    // Mach-O 的魔数按文件字节序存放：两种字节序都识别。
    const auto littleMagic = read32(header, 0, ByteOrder::Little);
    const auto bigMagic = read32(header, 0, ByteOrder::Big);
    if (littleMagic == 0xfeedface || littleMagic == 0xfeedfacf)
        return architectureName(read32(header, 4, ByteOrder::Little));
    if (bigMagic == 0xfeedface || bigMagic == 0xfeedfacf)
        return architectureName(read32(header, 4, ByteOrder::Big));
    // 通用（fat）二进制：每个架构条目 20 字节，优先返回本机架构的切片。
    if (bigMagic == 0xcafebabe || bigMagic == 0xcafebabf) {
        const auto count = read32(header, 4, ByteOrder::Big);
        QStringList slices;
        for (quint32 index = 0; index < count && index < 32; ++index) {
            const auto entry = 8 + static_cast<int>(index) * 20;
            if (entry + 4 > header.size()) break;
            const auto name = architectureName(read32(header, entry, ByteOrder::Big));
            if (!name.isEmpty() && !slices.contains(name)) slices << name;
        }
        if (slices.contains(nativeArchitecture())) return nativeArchitecture();
        return slices.isEmpty() ? QString() : slices.first();
    }
    return {};
}

} // namespace

QString executableArchitecture(const QString &executable)
{
    QFile file(executable);
    if (executable.trimmed().isEmpty() || !QFileInfo(executable).isFile()
        || !file.open(QIODevice::ReadOnly))
        return {};
    return architectureFromHeader(file.read(4096));
}

bool appliesToThisPlatform(const QJsonObject &library)
{
    const auto platform = platformName();
    if (!library.contains("rules")) return true;
    // Mojang evaluates matching rules from first to last.
    bool allowed = false;
    for (const auto &item : library.value("rules").toArray()) {
        const auto rule = item.toObject();
        const auto os = rule.value("os").toObject();
        if (os.contains("name") && os.value("name").toString() != platform) continue;
        if (os.contains("arch") && architecture(os.value("arch").toString()) != nativeArchitecture())
            continue;
        // Features such as demo mode or custom resolution are not requested here,
        // so a rule gated on them does not match.
        if (rule.contains("features")) continue;
        allowed = rule.value("action").toString() == "allow";
    }
    return allowed;
}

bool matchesThisArchitecture(const QString &libraryName, const QString &artifactPath)
{
    // Natives and arch-tagged natives are separate entries, e.g.
    // .../netty-transport-native-epoll-4.1.82.Final-linux-aarch_64.jar
    QString classifier = libraryName.section(':', -1);
    const auto fileName = QFileInfo(artifactPath).completeBaseName();
    if (!fileName.isEmpty()) classifier = fileName;
    const auto tag = classifier.section('-', -1);
    const bool tagged = tag == "x86_64" || tag == "aarch_64" || tag == "arm64" || tag == "x86";
    if (!tagged) return true;
    return architecture(tag) == nativeArchitecture();
}

bool safeRelative(const QString &path)
{
    return !path.isEmpty() && !path.contains(':') && !path.contains('\\')
        && !path.startsWith('/') && path != "." && path != ".." && !path.startsWith("../")
        && QDir::cleanPath(path) == path;
}

QString gameRootFor(const QString &versionDirectory)
{
    if (versionDirectory.isEmpty()) return {};
    const QFileInfo info(versionDirectory);
    QDir versions = info.dir();
    if (versions.dirName() != QStringLiteral("versions")) return {};
    if (!versions.cdUp()) return {};
    return versions.absolutePath();
}

QString libraryPath(const QJsonObject &library)
{
    const auto artifact = library.value(QStringLiteral("downloads")).toObject()
                              .value(QStringLiteral("artifact")).toObject();
    const auto declared = artifact.value(QStringLiteral("path")).toString();
    if (!declared.isEmpty()) return safeRelative(declared) ? declared : QString();
    const auto parts = library.value(QStringLiteral("name")).toString().split(':');
    if (parts.size() < 3 || parts.size() > 4) return {};
    const auto group = parts.at(0);
    const auto name = parts.at(1);
    const auto version = parts.at(2);
    if (group.isEmpty() || name.isEmpty() || version.isEmpty()) return {};
    auto path = group;
    path.replace('.', '/');
    path += '/' + name + '/' + version + '/' + name + '-' + version;
    if (parts.size() == 4 && !parts.at(3).isEmpty()) path += '-' + parts.at(3);
    path += QStringLiteral(".jar");
    return safeRelative(path) ? path : QString();
}

bool readObject(const QString &path, QJsonObject *object, QString *error)
{
    QFile file(path);
    if (!QFileInfo(path).isFile() || !file.open(QIODevice::ReadOnly)) {
        *error = i18n::text("install.version.error.readFailed").arg(path);
        return false;
    }
    if (file.size() > 32 * 1024 * 1024) {
        *error = i18n::text("install.version.error.descriptionTooLarge").arg(path);
        return false;
    }
    const auto doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject()) {
        *error = i18n::text("install.version.error.parseFailed").arg(path);
        return false;
    }
    *object = doc.object();
    return true;
}

namespace {

QJsonArray appendArguments(const QJsonArray &base, const QJsonArray &extra)
{
    auto result = base;
    for (const auto &item : extra) result.append(item);
    return result;
}

// 依赖库的族标识 group:artifact；版本不同的同族条目视为同一组件的替换。
QString libraryFamily(const QJsonObject &library)
{
    const auto parts = library.value(QStringLiteral("name")).toString().split(':');
    if (parts.size() < 3) return {};
    return parts.at(0) + ':' + parts.at(1);
}

QJsonArray layerLibraries(const QJsonObject &layer)
{
    QSet<QString> families;
    for (const auto &item : layer.value(QStringLiteral("libraries")).toArray()) {
        const auto family = libraryFamily(item.toObject());
        if (!family.isEmpty()) families.insert(family);
    }
    QJsonArray result;
    // 加载器层在前：同族替换（例如 Legacy Fabric 的 LWJGL 2 兼容库替换原版
    // LWJGL）必须先于原版被选择，classpath 与原生库解压都以加载器层为准。
    for (const auto &item : layer.value(QStringLiteral("libraries")).toArray())
        result.append(item);
    return result;
}

// 把一层版本描述叠加到已合并的原版元数据上：标量字段由外层覆盖，启动参数按
// 「原版在前、加载器在后」连接；依赖库里外层同族条目替换下层同族条目（加载器
// 层放在前面），inheritsFrom 不进入结果。
void mergeLayer(QJsonObject *merged, const QJsonObject &layer, bool base)
{
    for (auto it = layer.constBegin(); it != layer.constEnd(); ++it) {
        if (it.key() == QStringLiteral("inheritsFrom")
            || it.key() == QStringLiteral("libraries")
            || it.key() == QStringLiteral("arguments"))
            continue;
        // 新版 Forge 会写出空的 logging 对象；它表示不覆盖原版的日志配置，
        // 若直接合并会丢掉原版的 client 日志文件，就绪检查便误报缺项。
        if (it.key() == QStringLiteral("logging") && !it.value().isObject())
            continue;
        if (it.key() == QStringLiteral("logging")
            && it.value().toObject().isEmpty())
            continue;
        merged->insert(it.key(), it.value());
    }
    if (!base) {
        QSet<QString> replacedFamilies;
        for (const auto &item : layer.value(QStringLiteral("libraries")).toArray()) {
            const auto family = libraryFamily(item.toObject());
            if (!family.isEmpty()) replacedFamilies.insert(family);
        }
        auto libraries = layerLibraries(layer);
        for (const auto &item : merged->value(QStringLiteral("libraries")).toArray()) {
            const auto family = libraryFamily(item.toObject());
            if (!family.isEmpty() && replacedFamilies.contains(family)) continue;
            libraries.append(item);
        }
        merged->insert(QStringLiteral("libraries"), libraries);

        QJsonObject arguments = merged->value(QStringLiteral("arguments")).toObject();
        const auto extra = layer.value(QStringLiteral("arguments")).toObject();
        for (const auto &key : {QStringLiteral("game"), QStringLiteral("jvm")}) {
            const auto combined = appendArguments(arguments.value(key).toArray(),
                                                  extra.value(key).toArray());
            if (!combined.isEmpty()) arguments.insert(key, combined);
        }
        if (!arguments.isEmpty()) merged->insert(QStringLiteral("arguments"), arguments);
    }
}

QString gameArgumentValue(const QJsonObject &data, const QString &option)
{
    // 启动参数按「选项、值」成对出现；只匹配字符串，忽略带规则的对象项。
    const auto game = data.value(QStringLiteral("arguments")).toObject()
                          .value(QStringLiteral("game")).toArray();
    for (int index = 0; index + 1 < game.size(); ++index) {
        if (game.at(index).isString() && game.at(index).toString() == option
            && game.at(index + 1).isString())
            return game.at(index + 1).toString();
    }
    return {};
}

void detectLoader(const QJsonObject &data, LayeredVersion *version)
{
    QString fabricLoaderVersion;
    bool legacyFabric = false;
    bool quilt = false;
    bool neoForgeLibraries = false;
    bool forgeLibraries = false;
    for (const auto &entry : data.value(QStringLiteral("libraries")).toArray()) {
        const auto name = entry.toObject().value(QStringLiteral("name")).toString();
        const auto parts = name.split(':');
        if (parts.size() < 3) continue;
        // LiteLoader（历史 launchwrapper 加载器）以 com.mumfrey:liteloader 识别。
        if (parts.at(0) == QStringLiteral("com.mumfrey")
            && parts.at(1) == QStringLiteral("liteloader")) {
            version->loaderName = QStringLiteral("LiteLoader");
            version->loaderVersion = parts.at(2);
            return;
        }
        // NeoForge 1.20.1 仍带 net.minecraftforge 命名空间，但 FML 已经是
        // net.neoforged.fancymodloader；1.20.2 起包名也换成 net.neoforged。
        // net.neoforged 及其子组只出现在 NeoForge 1.20.2+ 与 NeoForge 1.20.1 的 FML 层里；
        // Forge 使用 net.minecraftforge:fmlloader。
        if (parts.at(0) == QStringLiteral("net.neoforged")
            || parts.at(0).startsWith(QStringLiteral("net.neoforged."))) {
            neoForgeLibraries = true;
        } else if (parts.at(0) == QStringLiteral("net.minecraftforge")
                   && (parts.at(1) == QStringLiteral("fmlloader")
                       || parts.at(1) == QStringLiteral("forge"))) {
            // Forge 1.13+ 由 fmlloader/bootstraplauncher 组成，库名里不再有 forge
            // 坐标；旧版则直接带 net.minecraftforge:forge，两者都识别为 Forge。
            forgeLibraries = true;
        }
        // Legacy Fabric 与 Fabric Loader 共用 net.fabricmc:fabric-loader 制品，
        // 区别在映射：Legacy Fabric 使用 net.legacyfabric:intermediary，现代 Fabric
        // 使用 net.fabricmc:intermediary。以映射判断家族，避免把 Legacy 误报成现代。
        if (parts.at(0) == QStringLiteral("net.legacyfabric")
            && parts.at(1) == QStringLiteral("intermediary"))
            legacyFabric = true;
        if (parts.at(0) == QStringLiteral("net.fabricmc")
            && parts.at(1) == QStringLiteral("fabric-loader")
            && fabricLoaderVersion.isEmpty())
            fabricLoaderVersion = parts.at(2);
        if (parts.at(0) == QStringLiteral("org.quiltmc")
            && parts.at(1) == QStringLiteral("quilt-loader"))
            quilt = true;
    }
    const auto neoForgeArgument = gameArgumentValue(data, QStringLiteral("--fml.neoForgeVersion"));
    if (neoForgeLibraries || !neoForgeArgument.isEmpty()) {
        version->loaderName = QStringLiteral("NeoForge");
        version->loaderVersion = !neoForgeArgument.isEmpty()
            ? neoForgeArgument
            : gameArgumentValue(data, QStringLiteral("--fml.forgeVersion"));
        return;
    }
    if (forgeLibraries) {
        version->loaderName = QStringLiteral("Forge");
        auto forgeVersion = gameArgumentValue(data, QStringLiteral("--fml.forgeVersion"));
        if (forgeVersion.isEmpty()) {
            for (const auto &entry : data.value(QStringLiteral("libraries")).toArray()) {
                const auto parts =
                    entry.toObject().value(QStringLiteral("name")).toString().split(':');
                if (parts.size() >= 3 && parts.at(0) == QStringLiteral("net.minecraftforge")
                    && (parts.at(1) == QStringLiteral("forge")
                        || parts.at(1) == QStringLiteral("fmlloader"))) {
                    auto build = parts.at(2);
                    if (!version->baseId.isEmpty()
                        && build.startsWith(version->baseId + QLatin1Char('-')))
                        build = build.mid(version->baseId.size() + 1);
                    forgeVersion = build;
                    break;
                }
            }
        }
        version->loaderVersion = forgeVersion;
        return;
    }
    if (legacyFabric && !fabricLoaderVersion.isEmpty()) {
        version->loaderName = QStringLiteral("Legacy Fabric");
        version->loaderVersion = fabricLoaderVersion;
        return;
    }
    if (!fabricLoaderVersion.isEmpty()) {
        version->loaderName = QStringLiteral("Fabric Loader");
        version->loaderVersion = fabricLoaderVersion;
        return;
    }
    if (quilt) {
        version->loaderName = QStringLiteral("Quilt Loader");
        for (const auto &entry : data.value(QStringLiteral("libraries")).toArray()) {
            const auto parts = entry.toObject().value(QStringLiteral("name")).toString().split(':');
            if (parts.size() >= 3 && parts.at(0) == QStringLiteral("org.quiltmc")
                && parts.at(1) == QStringLiteral("quilt-loader")) {
                version->loaderVersion = parts.at(2);
                break;
            }
        }
    }
}

} // namespace

bool resolveVersion(const QString &versionDirectory, LayeredVersion *version, QString *error)
{
    auto fail = [version, error](const QString &message) {
        if (version) *version = LayeredVersion{};
        if (error) *error = message;
        return false;
    };
    if (version) *version = LayeredVersion{};
    const QFileInfo target(QDir::fromNativeSeparators(versionDirectory));
    if (versionDirectory.isEmpty() || !target.isDir())
        return fail(i18n::text("install.version.error.versionDirMissing").arg(versionDirectory));
    const auto profileDirectory = target.absoluteFilePath();
    const auto profileId = target.fileName();
    QJsonObject current;
    QString readError;
    if (!readObject(profileDirectory + '/' + profileId + ".json", &current, &readError))
        return fail(readError);

    QVector<QJsonObject> layers;
    QStringList chain;
    QStringList directories;
    QString directory = profileDirectory;
    QString id = profileId;
    QSet<QString> visited;
    for (int depth = 0; depth < 8; ++depth) {
        if (visited.contains(id))
            return fail(i18n::text("install.version.error.inheritanceCycle").arg(chain.join(QStringLiteral(" → "))));
        visited.insert(id);
        chain << id;
        directories << directory;
        layers.append(current);
        // 版本描述自身必须声明可安全使用的标识；目录名可与之不同（旧导入目录），
        // 但空标识或越界标识会让就绪检查与启动无法判断这是哪个版本。
        const auto declared = current.value(QStringLiteral("id")).toString();
        if (declared.isEmpty() || !safeRelative(declared) || declared.contains('/'))
            return fail(i18n::text("install.version.error.invalidDeclaredId").arg(id, declared));
        if (!current.contains(QStringLiteral("inheritsFrom"))) {
            // 最外层在前，原版在最后。
            break;
        }
        const auto parent = current.value(QStringLiteral("inheritsFrom")).toString();
        if (parent.isEmpty() || !safeRelative(parent) || parent.contains('/'))
            return fail(i18n::text("install.version.error.invalidParentId").arg(id, parent));
        const auto gameRoot = gameRootFor(directory);
        if (gameRoot.isEmpty())
            return fail(i18n::text("install.version.error.gameRootUnknown").arg(parent));
        directory = gameRoot + QStringLiteral("/versions/") + parent;
        id = parent;
        QJsonObject parentObject;
        QString parentError;
        if (!readObject(directory + '/' + id + ".json", &parentObject, &parentError)) {
            return fail(i18n::text("install.version.error.parentNotFound").arg(id, parentError));
        }
        current = parentObject;
    }
    if (layers.last().contains(QStringLiteral("inheritsFrom")))
        return fail(i18n::text("install.version.error.tooManyLayers"));

    // 从原版开始逐层合并，最终 id 与主类来自最外层。
    QJsonObject merged = layers.last();
    merged.remove(QStringLiteral("inheritsFrom"));
    for (int index = layers.size() - 2; index >= 0; --index)
        mergeLayer(&merged, layers.at(index), false);

    LayeredVersion result;
    result.data = merged;
    result.profileDirectory = profileDirectory;
    result.baseDirectory = directories.last();
    result.baseId = layers.last().value(QStringLiteral("id")).toString();
    result.chain = chain;
    result.layered = layers.size() > 1;
    detectLoader(merged, &result);
    if (version) *version = result;
    if (error) error->clear();
    return true;
}

}

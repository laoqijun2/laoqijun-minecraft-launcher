// 持久离线 Qt 集成测试：真实 PackController + 真实 qml/dialogs/PackImportPane.qml，
// 全程无密钥、无网络（CURSEFORGE_API_KEY 明确清空），以临时 HOME 与临时游戏目录运行。
//
// 覆盖用户确认的行为：
//   1. LQJ 测试包里的本地内容（config / saves）可以取消勾选，必需远程 CurseForge 模组不能取消勾选；
//   2. 未配置 CURSEFORGE_API_KEY 时，必需远程模组因缺件导致导入失败，界面呈现可用的补齐按钮，
//      缺件未补齐前不能继续导入；
//   3. 选择内容错误但大小一致的文件（错 hash）必须被真实控制器以 SHA-256 校验失败拒绝，且不创建实例；
//   4. 选择正确文件后可以通过真实 QML 操作继续导入，创建独立实例；未勾选的本地存档不复制。
//
// QML 通过 tests/packui_harness.qml 外壳加载实际 PackImportPane.qml；测试只操作真实的
// PackController（不注入 FakePacks）。原生 FileDialog 在 offscreen 下不可驱动，因此选择文件后
// 调用面板自己的 applyReplacement(index, fileUrl)（即 FileDialog.onAccepted 的处理函数），
// 由它触发 controller.replaceFile；复选框、检查、开始导入均通过 QML 按钮/复选框的真实 click() 触发。
//
// 运行：
//   qmake6 -o build-pack-recovery/Makefile tests/packrecovery.pro
//   make -C build-pack-recovery -j2
//   QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software build-pack-recovery/tst_packrecovery -silent
#include "packcontroller.h"
#include "packfixture.h"

#include <QCryptographicHash>
#include <QDebug>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlError>
#include <QQuickItem>
#include <QSet>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>
#include <zlib.h>

namespace {

const QString kConfigPath = QStringLiteral("config/example.toml");
const QString kSavesPath = QStringLiteral("saves/world/level.dat");
const QString kRemotePath = QStringLiteral("mods/remote-mod.jar");

// 由 main 在创建 QGuiApplication 前设置的临时 HOME，用于断言测试与真实 HOME 隔离。
QString gTempHome;

QString yn(bool value) { return value ? QStringLiteral("true") : QStringLiteral("false"); }

QString checkName(int index) { return QStringLiteral("packEntryCheck-%1").arg(index); }
QString stateName(int index) { return QStringLiteral("packEntryState-%1").arg(index); }
QString detailName(int index) { return QStringLiteral("packEntryDetail-%1").arg(index); }
QString repairName(int index) { return QStringLiteral("packEntryRepair-%1").arg(index); }

QString harnessPath()
{
    const QString found = QFINDTESTDATA("packui_harness.qml");
    if (!found.isEmpty() && QFileInfo::exists(found))
        return QFileInfo(found).absoluteFilePath();
    const QStringList candidates{
        QDir::current().absoluteFilePath(QStringLiteral("tests/packui_harness.qml")),
        QDir::current().absoluteFilePath(QStringLiteral("../tests/packui_harness.qml")),
        QDir(QCoreApplication::applicationDirPath()).absoluteFilePath(QStringLiteral("../tests/packui_harness.qml")),
        QDir(QCoreApplication::applicationDirPath()).absoluteFilePath(QStringLiteral("tests/packui_harness.qml")),
    };
    for (const auto &candidate : candidates) {
        if (QFileInfo::exists(candidate))
            return QFileInfo(candidate).canonicalFilePath();
    }
    return {};
}

bool writeFile(const QString &path, const QByteArray &data)
{
    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
        return false;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    return file.write(data) == data.size();
}

QByteArray readBytes(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// 同时遍历 QObject 子树与 QQuickItem 可视子项：ListView 委托可能不在 QObject 子树里。
void collectDeep(QObject *object, QList<QObject *> &out, QSet<QObject *> &seen)
{
    if (!object || seen.contains(object))
        return;
    seen.insert(object);
    out << object;
    if (auto *item = qobject_cast<QQuickItem *>(object)) {
        for (QQuickItem *child : item->childItems())
            collectDeep(child, out, seen);
    }
    for (QObject *child : object->children())
        collectDeep(child, out, seen);
}

QList<QObject *> deepObjects(QObject *root)
{
    QList<QObject *> out;
    QSet<QObject *> seen;
    collectDeep(root, out, seen);
    return out;
}

bool isAttached(QObject *object)
{
    auto *item = qobject_cast<QQuickItem *>(object);
    return !item || item->window() != nullptr;
}

QObject *findDeep(QObject *root, const QString &name)
{
    QObject *fallback = nullptr;
    for (auto *object : deepObjects(root)) {
        if (object->objectName() != name)
            continue;
        if (isAttached(object))
            return object;
        if (!fallback)
            fallback = object;
    }
    return fallback;
}

QObject *waitForObject(QObject *root, const QString &name, int timeoutMs = 8000)
{
    QElapsedTimer timer;
    timer.start();
    do {
        if (QObject *object = findDeep(root, name))
            return object;
        QTest::qWait(20);
    } while (timer.elapsed() < timeoutMs);
    return nullptr;
}

QString textOf(QObject *root, const QString &name)
{
    QObject *label = findDeep(root, name);
    return label ? label->property("text").toString() : QStringLiteral("<missing %1>").arg(name);
}

bool enabledOf(QObject *root, const QString &name)
{
    QObject *object = findDeep(root, name);
    return object && object->property("enabled").toBool();
}

bool checkedOf(QObject *root, const QString &name)
{
    QObject *object = findDeep(root, name);
    return object && object->property("checked").toBool();
}

// 生效可见性（考虑父项隐藏）：用于断言「补齐文件…」按钮确实出现在缺件行里。
bool shownOf(QObject *root, const QString &name)
{
    auto *item = qobject_cast<QQuickItem *>(findDeep(root, name));
    return item && item->isVisible();
}

// 用 QQC2 的 click() 槽触发按钮：既发出 clicked 信号，也完成复选切换；禁用时不触发。
bool click(QObject *object)
{
    return object && QMetaObject::invokeMethod(object, "click");
}

bool invokeTwoVariants(QObject *object, const char *method, const QVariant &first, const QVariant &second)
{
    return object && QMetaObject::invokeMethod(object, method, Q_ARG(QVariant, first), Q_ARG(QVariant, second));
}

int entryIndex(const QVariantList &entries, const QString &path)
{
    for (int i = 0; i < entries.size(); ++i) {
        if (entries.at(i).toMap().value(QStringLiteral("path")).toString() == path)
            return i;
    }
    return -1;
}

QVariantMap entryFor(PackController &controller, const QString &path)
{
    const QVariantList entries = controller.entries();
    const int index = entryIndex(entries, path);
    return index >= 0 ? entries.at(index).toMap() : QVariantMap();
}

bool waitIdle(PackController &controller, int timeoutMs = 30000)
{
    QElapsedTimer timer;
    timer.start();
    while (controller.busy() && timer.elapsed() < timeoutMs)
        QTest::qWait(20);
    if (controller.busy())
        return false;
    QTest::qWait(60);
    return true;
}

bool hasInstanceNamed(const QString &name)
{
    InstanceStore store;
    store.load();
    const QList<GameInstance> all = store.instances();
    for (const auto &item : all) {
        if (item.name == name)
            return true;
    }
    return false;
}

// 用于把真实控制器条目与 QML 呈现同时打印出来：测试失败时便于定位是控制器规则还是界面/桩语义不一致。
QString uiLine(QObject *root, int index)
{
    return QStringLiteral("  UI #%1 state=[%2] check{enabled=%3 checked=%4} repair{found=%5 shown=%6 enabled=%7 text=[%8]} detail=[%9]")
        .arg(index)
        .arg(textOf(root, stateName(index)))
        .arg(yn(enabledOf(root, checkName(index))))
        .arg(yn(checkedOf(root, checkName(index))))
        .arg(yn(findDeep(root, repairName(index)) != nullptr))
        .arg(yn(shownOf(root, repairName(index))))
        .arg(yn(enabledOf(root, repairName(index))))
        .arg(textOf(root, repairName(index)))
        .arg(textOf(root, detailName(index)));
}

struct PaneEnv;
void dumpState(PaneEnv &env, const QString &label);

struct PackPaths {
    QString name;
    QString archive;
    QString correctFile;
    QString wrongFile;
    QByteArray config;
    QByteArray saves;
    QByteArray correctMod;
};

// 构造真实 LQJ 归档：data/config、data/saves 是包内本地内容；mods.txt 声明一个必需 CurseForge 模组，
// 并带 size 与正确内容的 SHA-256，供「错 hash / 正确 hash」两种本地补齐校验。
bool makePack(LocalGame &g, const QString &name, PackPaths *out, QString *why)
{
    out->name = name;
    out->config = QByteArrayLiteral("enable=true\n");
    out->saves = QByteArrayLiteral("private-world-data\n");
    out->correctMod = QByteArrayLiteral("correct-mod-content");
    const QByteArray wrongMod = QByteArrayLiteral("wrong-mod-content!!");
    if (out->correctMod.size() != wrongMod.size()) {
        *why = QStringLiteral("测试夹具错误：正确/错误模组大小不一致");
        return false;
    }
    out->archive = g.temp.filePath(QStringLiteral("recovery-pack.7z"));
    out->correctFile = g.temp.filePath(QStringLiteral("picked/good-mod.jar"));
    out->wrongFile = g.temp.filePath(QStringLiteral("picked/wrong-mod.jar"));
    if (!writeFile(out->correctFile, out->correctMod) || !writeFile(out->wrongFile, wrongMod)) {
        *why = QStringLiteral("无法写入待补齐的本地文件");
        return false;
    }
    const QString root = g.temp.filePath(QStringLiteral("pack-src"));
    if (!writeFile(root + QStringLiteral("/config/example.toml"), out->config)
        || !writeFile(root + QStringLiteral("/saves/world/level.dat"), out->saves)) {
        *why = QStringLiteral("无法写入整合包本地内容");
        return false;
    }
    packs::Manifest manifest;
    manifest.format = QStringLiteral("LQJ");
    manifest.name = name;
    manifest.icon = QStringLiteral("applications-games");
    manifest.description = QStringLiteral("恢复测试：本地配置与存档 + 远程必需模组");
    manifest.version = QStringLiteral("1.2.0");
    manifest.minecraft = QStringLiteral("1.20.1");
    manifest.loader = QStringLiteral("none");
    packs::File remote;
    remote.path = kRemotePath;
    remote.platform = QStringLiteral("curseforge");
    remote.projectId = QStringLiteral("123456");
    remote.versionId = QStringLiteral("7890123");
    remote.sha256 = QString::fromLatin1(QCryptographicHash::hash(out->correctMod, QCryptographicHash::Sha256).toHex());
    remote.size = out->correctMod.size();
    remote.required = true;
    remote.title = QStringLiteral("远程必需模组");
    manifest.files.append(remote);
    packs::Context ctx;
    if (!packs::writeLqj(root, manifest, QStringList{QStringLiteral("config"), QStringLiteral("saves")},
                         out->archive, ctx, why))
        return false;
    if (!readBytes(out->archive).startsWith(QByteArray::fromHex("377abcaf271c"))) {
        *why = QStringLiteral("测试包不是 7z 归档");
        return false;
    }
    return true;
}


QString sha256hexR(const QByteArray &data)
{
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

// 只含 stored 条目的最小合法 JAR：供组件导入测试做真实哈希与结构校验。
QByteArray storedJarR(const QString &marker)
{
    const QByteArray manifest = QByteArrayLiteral("Manifest-Version: 1.0\r\n\r\n");
    const QList<QPair<QString, QByteArray>> entries{
        {QStringLiteral("META-INF/MANIFEST.MF"), manifest},
        {QStringLiteral("patch/") + marker + QStringLiteral(".class"), marker.toUtf8()},
    };
    QByteArray out, central;
    auto u16 = [](QByteArray *b, quint16 v) {
        b->append(char(v & 0xff));
        b->append(char((v >> 8) & 0xff));
    };
    auto u32 = [](QByteArray *b, quint32 v) {
        for (int i = 0; i < 4; ++i) b->append(char((v >> (8 * i)) & 0xff));
    };
    for (const auto &entry : entries) {
        const auto name = entry.first.toUtf8();
        const auto &data = entry.second;
        const quint32 crc = quint32(crc32(quint32(crc32(0L, Z_NULL, 0)),
                                          reinterpret_cast<const Bytef *>(data.constData()),
                                          uInt(data.size())));
        const quint32 offset = quint32(out.size());
        u32(&out, 0x04034b50); u16(&out, 20); u16(&out, 0); u16(&out, 0); u16(&out, 0); u16(&out, 0);
        u32(&out, crc); u32(&out, quint32(data.size())); u32(&out, quint32(data.size()));
        u16(&out, quint16(name.size())); u16(&out, 0);
        out.append(name); out.append(data);
        u32(&central, 0x02014b50); u16(&central, 20); u16(&central, 20); u16(&central, 0); u16(&central, 0);
        u16(&central, 0); u16(&central, 0); u32(&central, crc); u32(&central, quint32(data.size()));
        u32(&central, quint32(data.size())); u16(&central, quint16(name.size())); u16(&central, 0);
        u16(&central, 0); u16(&central, 0); u16(&central, 0); u32(&central, 0); u32(&central, offset);
        central.append(name);
    }
    const quint32 cdOffset = quint32(out.size());
    out.append(central);
    u32(&out, 0x06054b50); u16(&out, 0); u16(&out, 0); u16(&out, quint16(entries.size()));
    u16(&out, quint16(entries.size())); u32(&out, quint32(central.size())); u32(&out, cdOffset); u16(&out, 0);
    return out;
}

// 已安装好的独立 OptiFine 1.20.1 + HD_U_I6 夹具（官方安装器产物形态）：组件导入复用该目录。
bool installOptiFineProfile(LocalGame &g)
{
    const auto i6lib = QFINDTESTDATA("fixtures/optifine/OptiFine-1.20.1_HD_U_I6.library.synthetic.jar");
    const auto lw = QFINDTESTDATA("fixtures/optifine/launchwrapper-of-2.3.synthetic.jar");
    if (i6lib.isEmpty() || lw.isEmpty()) return false;
    // 基础 1.20.1 版本描述补齐客户端 SHA1/大小，供 OptiFine 原版核对（与官方安装流程一致）。
    const QByteArray jarBytes = "abc";
    const QJsonObject client{
        {QStringLiteral("sha1"), QString::fromLatin1(QCryptographicHash::hash(jarBytes, QCryptographicHash::Sha1).toHex())},
        {QStringLiteral("size"), jarBytes.size()}};
    const QJsonObject baseJson{
        {QStringLiteral("id"), QStringLiteral("1.20.1")},
        {QStringLiteral("type"), QStringLiteral("release")},
        {QStringLiteral("mainClass"), QStringLiteral("example.Main")},
        {QStringLiteral("downloads"), QJsonObject{{QStringLiteral("client"), client}}},
        {QStringLiteral("libraries"),
         QJsonArray{QJsonObject{{QStringLiteral("downloads"),
                                  QJsonObject{{QStringLiteral("artifact"),
                                               QJsonObject{{QStringLiteral("path"), QStringLiteral("core.jar")},
                                                           {QStringLiteral("size"), 3}}}}}}}},
        {QStringLiteral("assetIndex"), QJsonObject{{QStringLiteral("id"), QStringLiteral("5")}}},
        {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("game"), QJsonArray{}}, {QStringLiteral("jvm"), QJsonArray{}}}},
        {QStringLiteral("javaVersion"), QJsonObject{{QStringLiteral("majorVersion"), 17}}},
    };
    if (!writeFile(g.version + QStringLiteral("/1.20.1.json"),
                   QJsonDocument(baseJson).toJson(QJsonDocument::Indented)))
        return false;
    const auto id = QStringLiteral("1.20.1-OptiFine_HD_U_I6");
    const QJsonObject profile{
        {QStringLiteral("id"), id}, {QStringLiteral("inheritsFrom"), QStringLiteral("1.20.1")},
        {QStringLiteral("type"), QStringLiteral("release")},
        {QStringLiteral("mainClass"), QStringLiteral("net.minecraft.launchwrapper.Launch")},
        {QStringLiteral("libraries"),
         QJsonArray{QJsonObject{{QStringLiteral("name"), QStringLiteral("optifine:OptiFine:1.20.1_HD_U_I6")}},
                    QJsonObject{{QStringLiteral("name"), QStringLiteral("optifine:launchwrapper-of:2.3")}}}},
        {QStringLiteral("arguments"),
         QJsonObject{{QStringLiteral("game"), QJsonArray{QStringLiteral("--tweakClass"), QStringLiteral("optifine.OptiFineTweaker")}},
                     {QStringLiteral("jvm"), QJsonArray{}}}},
    };
    return writeFile(g.game + QStringLiteral("/versions/") + id + '/' + id + QStringLiteral(".json"),
                     QJsonDocument(profile).toJson(QJsonDocument::Indented))
        && writeFile(g.game + QStringLiteral("/versions/") + id + '/' + id + QStringLiteral(".jar"),
                     QByteArrayLiteral("abc"))
        && writeFile(g.game + QStringLiteral("/libraries/optifine/OptiFine/1.20.1_HD_U_I6/OptiFine-1.20.1_HD_U_I6.jar"),
                     readBytes(i6lib))
        && writeFile(g.game + QStringLiteral("/libraries/optifine/launchwrapper-of/2.3/launchwrapper-of-2.3.jar"),
                     readBytes(lw));
}

struct ComponentPackPaths {
    QString name;
    QString archive;
    QString hashAlpha, hashBeta, hashReplacement;
    QString manualPatchJar, wrongPatchJar;
    QString replacementJar, wrongReplacementJar;
    QString optiFineInstaller, wrongOptiFineInstaller;
    QByteArray config;
};

// 构造带组件的真实 LQJ 归档：随包补丁 alpha 在 data/.lqj-patches/；未随包补丁 beta、
// 替换 JAR 与 OptiFine 只在 components= 里记录，需玩家手选匹配的本地文件。
bool makeComponentPack(LocalGame &g, const QString &name, ComponentPackPaths *out, QString *why)
{
    out->name = name;
    out->config = QByteArrayLiteral("enable=true\n");
    const auto jarAlpha = storedJarR(QStringLiteral("alpha"));
    const auto jarBeta = storedJarR(QStringLiteral("beta"));
    const auto jarReplacement = storedJarR(QStringLiteral("replacement"));
    const auto jarWrongBeta = storedJarR(QStringLiteral("wrong-beta"));
    const auto jarWrongReplacement = storedJarR(QStringLiteral("wrong-replacement"));
    out->hashAlpha = sha256hexR(jarAlpha);
    out->hashBeta = sha256hexR(jarBeta);
    out->hashReplacement = sha256hexR(jarReplacement);
    out->archive = g.temp.filePath(QStringLiteral("component-pack.7z"));
    out->manualPatchJar = g.temp.filePath(QStringLiteral("picked/beta.jar"));
    out->wrongPatchJar = g.temp.filePath(QStringLiteral("picked/wrong-beta.jar"));
    out->replacementJar = g.temp.filePath(QStringLiteral("picked/client-repl.jar"));
    out->wrongReplacementJar = g.temp.filePath(QStringLiteral("picked/wrong-repl.jar"));
    out->optiFineInstaller = g.temp.filePath(QStringLiteral("picked/OptiFine_1.20.1_HD_U_I6.jar"));
    out->wrongOptiFineInstaller = g.temp.filePath(QStringLiteral("picked/OptiFine_1.20.1_HD_U_I5.jar"));
    const auto i6 = QFINDTESTDATA("fixtures/optifine/OptiFine_1.20.1_HD_U_I6.synthetic.jar");
    const auto i5 = QFINDTESTDATA("fixtures/optifine/OptiFine_1.20.1_HD_U_I5.synthetic.jar");
    if (i6.isEmpty() || i5.isEmpty()) {
        *why = QStringLiteral("缺少 OptiFine 测试夹具");
        return false;
    }
    if (!writeFile(out->manualPatchJar, jarBeta) || !writeFile(out->wrongPatchJar, jarWrongBeta)
        || !writeFile(out->replacementJar, jarReplacement)
        || !writeFile(out->wrongReplacementJar, jarWrongReplacement)
        || !writeFile(out->optiFineInstaller, readBytes(i6))
        || !writeFile(out->wrongOptiFineInstaller, readBytes(i5))) {
        *why = QStringLiteral("无法写入待补齐的本地组件文件");
        return false;
    }
    const QString root = g.temp.filePath(QStringLiteral("component-src"));
    const QString blob = root + QStringLiteral("/.launcher/components/blobs/") + out->hashAlpha
        + QStringLiteral(".jar");
    if (!writeFile(root + QStringLiteral("/config/example.toml"), out->config)
        || !writeFile(blob, jarAlpha)) {
        *why = QStringLiteral("无法写入组件整合包源目录");
        return false;
    }
    const QString plan = QStringLiteral(
        "{\"schema\":1,\"patches\":["
        "{\"hash\":\"%1\",\"name\":\"alpha.jar\",\"enabled\":true,\"bundled\":true},"
        "{\"hash\":\"%2\",\"name\":\"beta.jar\",\"enabled\":true,\"bundled\":false}],"
        "\"replacement\":{\"hash\":\"%3\",\"name\":\"client-repl.jar\",\"enabled\":true},"
        "\"optiFine\":\"HD_U_I6\"}")
        .arg(out->hashAlpha, out->hashBeta, out->hashReplacement);
    packs::Manifest manifest;
    manifest.format = QStringLiteral("LQJ");
    manifest.name = name;
    manifest.icon = QStringLiteral("applications-games");
    manifest.description = QStringLiteral("组件导入：随包补丁 + 手选补丁/替换/OptiFine");
    manifest.version = QStringLiteral("1.0.0");
    manifest.minecraft = QStringLiteral("1.20.1");
    manifest.loader = QStringLiteral("none");
    manifest.componentPlan = plan;
    packs::Context ctx;
    if (!packs::writeLqj(root, manifest, QStringList{QStringLiteral("config")}, out->archive, ctx, why,
                         QMap<QString, QString>{{out->hashAlpha, blob}}))
        return false;
    if (!readBytes(out->archive).startsWith(QByteArray::fromHex("377abcaf271c"))) {
        *why = QStringLiteral("组件测试包不是 7z 归档");
        return false;
    }
    return true;
}

struct PaneEnv {
    LocalGame g;
    PackPaths pack;
    PackController controller;
    QQmlApplicationEngine engine;
    QObject *root = nullptr;
    QObject *pane = nullptr;
    QStringList warnings;

    bool load(const QString &packName, QString *why)
    {
        if (!makePack(g, packName, &pack, why))
            return false;
        return openPane(why);
    }

    // 组件导入测试：包已由 makeComponentPack 生成并填入 pack，只负责装入同一 QML 外壳。
    bool openPane(QString *why)
    {
        controller.setSetup(g.setup);
        controller.setGuard([] { return QString(); });
        engine.rootContext()->setContextProperty(QStringLiteral("packs"), &controller);
        QObject::connect(&engine, &QQmlEngine::warnings, &engine, [this](const QList<QQmlError> &list) {
            for (const auto &error : list)
                warnings << error.toString();
        });
        const QString harness = harnessPath();
        if (harness.isEmpty()) {
            *why = QStringLiteral("找不到 tests/packui_harness.qml（请从仓库根目录或 build 目录运行，或保留源码目录）");
            return false;
        }
        engine.load(QUrl::fromLocalFile(harness));
        if (engine.rootObjects().isEmpty()) {
            *why = QStringLiteral("QML 外壳加载失败：") + warnings.join(QStringLiteral(" | "));
            return false;
        }
        root = engine.rootObjects().constFirst();
        root->setProperty("width", 1000);
        root->setProperty("height", 1000);
        root->setProperty("paneSource", QStringLiteral("../qml/dialogs/PackImportPane.qml"));
        pane = waitForObject(root, QStringLiteral("packImportPane"), 10000);
        if (!pane) {
            *why = QStringLiteral("PackImportPane 未加载：") + warnings.join(QStringLiteral(" | "));
            return false;
        }
        return true;
    }
};

void dumpState(PaneEnv &env, const QString &label)
{
    QStringList out;
    out << QStringLiteral("=== %1 ===").arg(label);
    out << QStringLiteral("controller{busy=%1 error=[%2] status=[%3] previewName=[%4]}")
               .arg(yn(env.controller.busy()))
               .arg(env.controller.error())
               .arg(env.controller.status())
               .arg(env.controller.preview().value(QStringLiteral("name")).toString());
    const QVariantList entries = env.controller.entries();
    for (int i = 0; i < entries.size(); ++i) {
        const QVariantMap row = entries.at(i).toMap();
        out << QStringLiteral("  ctrl #%1 path=[%2] required=%3 selected=%4 local=%5 missing=%6 error=[%7] replacement=[%8]")
                   .arg(i)
                   .arg(row.value(QStringLiteral("path")).toString())
                   .arg(yn(row.value(QStringLiteral("required")).toBool()))
                   .arg(yn(row.value(QStringLiteral("selected")).toBool()))
                   .arg(yn(row.value(QStringLiteral("local")).toBool()))
                   .arg(yn(row.value(QStringLiteral("missing")).toBool()))
                   .arg(row.value(QStringLiteral("error")).toString())
                   .arg(row.value(QStringLiteral("replacement")).toString());
    }
    for (int i = 0; i < entries.size(); ++i)
        out << uiLine(env.root, i);
    out << QStringLiteral("buttons: import{enabled=%1} header=[%2] hint=[%3] status=[%4]")
               .arg(yn(enabledOf(env.root, QStringLiteral("packImportButton"))))
               .arg(textOf(env.root, QStringLiteral("packEntriesHeader")))
               .arg(textOf(env.root, QStringLiteral("packSelectionHint")))
               .arg(textOf(env.root, QStringLiteral("packStatusText")));
    qInfo().noquote() << out.join(QLatin1Char('\n'));
}

// 通过 QML「检查整合包」按钮触发真实 controller.inspectSource(archive) 并等待预览。
bool inspectPack(PaneEnv &env, QString *why)
{
    QObject *field = findDeep(env.root, QStringLiteral("packSourceField"));
    if (!field) {
        *why = QStringLiteral("找不到整合包来源输入框");
        return false;
    }
    field->setProperty("text", env.pack.archive);
    QObject *inspect = findDeep(env.root, QStringLiteral("packInspectButton"));
    if (!inspect || !click(inspect)) {
        *why = QStringLiteral("检查整合包按钮不可用");
        return false;
    }
    if (!waitIdle(env.controller)) {
        *why = QStringLiteral("读取整合包超时");
        return false;
    }
    if (!env.controller.error().isEmpty()) {
        *why = QStringLiteral("读取整合包失败：") + env.controller.error();
        return false;
    }
    if (env.controller.preview().value(QStringLiteral("minecraft")).toString() != QStringLiteral("1.20.1")) {
        *why = QStringLiteral("预览未就绪（minecraft 不是 1.20.1）");
        return false;
    }
    if (env.controller.entries().size() != 3) {
        *why = QStringLiteral("预览条目数不是 3，实际 %1").arg(env.controller.entries().size());
        return false;
    }
    return true;
}

bool waitEntries(PaneEnv &env, int timeoutMs = 8000)
{
    QElapsedTimer timer;
    timer.start();
    do {
        if (findDeep(env.root, checkName(0)) && findDeep(env.root, checkName(1)) && findDeep(env.root, checkName(2)))
            return true;
        QTest::qWait(25);
    } while (timer.elapsed() < timeoutMs);
    return false;
}

// 补齐/更换本地文件：原生 FileDialog 在 offscreen 下不可驱动，直接调用面板自己的
// applyReplacement(index, fileUrl)——它与 FileDialog.onAccepted 调用的是同一个处理函数。
bool applyReplacement(PaneEnv &env, int index, const QString &filePath)
{
    return invokeTwoVariants(env.pane, "applyReplacement", QVariant(index),
                             QVariant(QUrl::fromLocalFile(filePath).toString()));
}

class PackRecoveryTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void localContentCanBeUncheckedAndRequiredRemoteIsLocked();
    void missingRemoteShowsUsableRepairButtonAndBlocksContinue();
    void wrongHashIsRejectedAndCorrectHashCreatesIndependentInstance();
    void uncheckedLocalSavesAreNotCopiedAfterRepair();
    void componentsNeedManualFilesAndImportWithPlan();
};

void PackRecoveryTest::initTestCase()
{
    QVERIFY2(!gTempHome.isEmpty(), "main 未设置临时 HOME");
    QCOMPARE(QDir::homePath(), gTempHome);
    QVERIFY2(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation).startsWith(gTempHome),
             qPrintable(QStringLiteral("应用数据目录不在临时 HOME 下：")
                        + QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)));
    QVERIFY2(qEnvironmentVariableIsEmpty("CURSEFORGE_API_KEY"), "测试必须无 CurseForge API Key 运行");
    QVERIFY2(QFileInfo(gTempHome).isDir(), "临时 HOME 不存在");
}

// ---------------------------------------------------------------------------
// A. 本地内容可以取消勾选；必需远程 CurseForge 模组不能取消勾选。
// ---------------------------------------------------------------------------
void PackRecoveryTest::localContentCanBeUncheckedAndRequiredRemoteIsLocked()
{
    PaneEnv env;
    QString why;
    QVERIFY2(env.load(QStringLiteral("勾选测试包"), &why), qPrintable(why));
    QVERIFY2(inspectPack(env, &why), qPrintable(why));
    QVERIFY2(waitEntries(env), "预览条目未在 QML 中呈现");
    dumpState(env, QStringLiteral("A: 预览完成"));

    const QVariantList entries = env.controller.entries();
    const int config = entryIndex(entries, kConfigPath);
    const int saves = entryIndex(entries, kSavesPath);
    const int remote = entryIndex(entries, kRemotePath);
    QVERIFY2(config >= 0 && saves >= 0 && remote >= 0, "预览条目缺少本地配置、本地存档或远程必需模组");

    // 本地内容来自包内（data/）：界面应标为「包内文件」，并且复选框可用、默认勾选。
    QVERIFY2(enabledOf(env.root, checkName(saves)), "本地存档来自包内，应可取消勾选（复选框不应被锁定）");
    QVERIFY2(checkedOf(env.root, checkName(saves)), "本地存档初始应勾选");
    QVERIFY2(textOf(env.root, stateName(saves)) == QStringLiteral("包内文件"),
             qPrintable(QStringLiteral("本地存档状态标签应为「包内文件」，实际：") + textOf(env.root, stateName(saves))));
    QVERIFY2(enabledOf(env.root, checkName(config)), "本地配置来自包内，应可取消勾选（复选框不应被锁定）");
    QVERIFY2(checkedOf(env.root, checkName(config)), "本地配置初始应勾选");
    QVERIFY2(textOf(env.root, stateName(config)) == QStringLiteral("包内文件"),
             qPrintable(QStringLiteral("本地配置状态标签应为「包内文件」，实际：") + textOf(env.root, stateName(config))));

    // 通过真实 QML 复选框 click 触发 PackController::setSelected：取消本地存档。
    QVERIFY2(click(findDeep(env.root, checkName(saves))), "无法点击本地存档复选框");
    QTRY_VERIFY(!entryFor(env.controller, kSavesPath).value(QStringLiteral("selected")).toBool());
    QTRY_VERIFY(!checkedOf(env.root, checkName(saves)));
    QVERIFY2(entryFor(env.controller, kConfigPath).value(QStringLiteral("selected")).toBool(), "取消本地存档不应影响本地配置的勾选");
    QVERIFY2(checkedOf(env.root, checkName(config)), "本地配置应保持勾选");
    QVERIFY2(env.controller.error().isEmpty(), "取消本地内容不应产生错误");

    // 本地配置同样可以取消勾选并重新勾选（真实复选框 → setSelected 往返）。
    QVERIFY2(click(findDeep(env.root, checkName(config))), "无法点击本地配置复选框");
    QTRY_VERIFY(!entryFor(env.controller, kConfigPath).value(QStringLiteral("selected")).toBool());
    QTRY_VERIFY(!checkedOf(env.root, checkName(config)));
    QVERIFY2(click(findDeep(env.root, checkName(config))), "无法重新勾选本地配置复选框");
    QTRY_VERIFY(entryFor(env.controller, kConfigPath).value(QStringLiteral("selected")).toBool());
    QTRY_VERIFY(checkedOf(env.root, checkName(config)));
    QVERIFY2(env.controller.error().isEmpty(), "取消/重新勾选本地内容不应产生错误");

    // 必需远程 CurseForge 模组：初始为「远程下载」，复选框被锁定，点击也不能取消勾选。
    QVERIFY2(textOf(env.root, stateName(remote)) == QStringLiteral("远程下载"),
             qPrintable(QStringLiteral("远程模组初始状态标签应为「远程下载」，实际：") + textOf(env.root, stateName(remote))));
    QVERIFY2(!enabledOf(env.root, checkName(remote)), "必需远程模组应被锁定，不允许取消勾选");
    QVERIFY2(checkedOf(env.root, checkName(remote)), "必需远程模组初始应勾选");
    QVERIFY(click(findDeep(env.root, checkName(remote))));
    QTest::qWait(80);
    QVERIFY2(entryFor(env.controller, kRemotePath).value(QStringLiteral("selected")).toBool(), "尝试取消必需远程模组后，控制器仍应保持勾选");
    QVERIFY2(checkedOf(env.root, checkName(remote)), "尝试取消必需远程模组后，界面仍应保持勾选");
    QVERIFY2(entryFor(env.controller, kConfigPath).value(QStringLiteral("selected")).toBool(), "锁定检查不应改变本地配置的勾选");
    dumpState(env, QStringLiteral("A: 勾选/锁定操作后"));
}

// ---------------------------------------------------------------------------
// B. 无 key 触发缺件：界面呈现可用的补齐按钮，且缺件未补齐前不能继续导入。
// ---------------------------------------------------------------------------
void PackRecoveryTest::missingRemoteShowsUsableRepairButtonAndBlocksContinue()
{
    PaneEnv env;
    QString why;
    QVERIFY2(env.load(QStringLiteral("缺件测试包"), &why), qPrintable(why));
    QVERIFY2(inspectPack(env, &why), qPrintable(why));
    QVERIFY2(waitEntries(env), "预览条目未在 QML 中呈现");
    const QVariantList entries = env.controller.entries();
    const int remote = entryIndex(entries, kRemotePath);
    QVERIFY2(remote >= 0, "预览缺少远程 CurseForge 模组");
    QVERIFY2(enabledOf(env.root, QStringLiteral("packImportButton")), "预览完成后「开始导入」应可用");

    // 未配置 CURSEFORGE_API_KEY：真实控制器在准备阶段把远程必需模组标为缺件，且不访问网络。
    QVERIFY2(click(findDeep(env.root, QStringLiteral("packImportButton"))), "无法点击「开始导入」");
    QVERIFY2(waitIdle(env.controller), "无 key 导入等待超时");
    dumpState(env, QStringLiteral("B: 无 key 导入失败后"));
    QVERIFY2(!env.controller.error().isEmpty(), "无 key 时远程必需模组应导致导入失败（缺件）");
    QVERIFY2(env.controller.error().contains(QStringLiteral("1 个文件未能取得")),
             qPrintable(QStringLiteral("错误信息未说明缺件：") + env.controller.error()));
    QVERIFY2(env.controller.error().contains(QStringLiteral("手动补齐")),
             qPrintable(QStringLiteral("错误信息未引导手动补齐：") + env.controller.error()));
    const QVariantMap missing = entryFor(env.controller, kRemotePath);
    QVERIFY2(missing.value(QStringLiteral("selected")).toBool(), "缺件的必需远程模组应保持勾选");
    QVERIFY2(missing.value(QStringLiteral("missing")).toBool(), "缺件的必需远程模组应标记 missing");
    QVERIFY2(missing.value(QStringLiteral("error")).toString().contains(QStringLiteral("CurseForge API Key")),
             qPrintable(QStringLiteral("缺件原因应指出缺少 CurseForge API Key：") + missing.value(QStringLiteral("error")).toString()));
    QVERIFY2(missing.value(QStringLiteral("error")).toString().contains(QStringLiteral("手动选择对应文件")),
             qPrintable(QStringLiteral("缺件原因应引导手动选择文件：") + missing.value(QStringLiteral("error")).toString()));
    QTRY_COMPARE(textOf(env.root, stateName(remote)), QStringLiteral("缺件"));

    QObject *repair = waitForObject(env.root, repairName(remote));
    QVERIFY2(repair, "缺件行未呈现「补齐文件…」按钮");
    QVERIFY2(shownOf(env.root, repairName(remote)), "缺件行的补齐按钮应可见");
    QVERIFY2(enabledOf(env.root, repairName(remote)), "缺件行的补齐按钮应可用");
    QCOMPARE(textOf(env.root, repairName(remote)), QStringLiteral("补齐文件…"));
    QVERIFY2(!enabledOf(env.root, QStringLiteral("packImportButton")), "缺件未补齐前不应允许继续点击「开始导入」");
    QVERIFY2(!hasInstanceNamed(env.pack.name), "缺件未补齐时不应创建实例");
    dumpState(env, QStringLiteral("B: 检查补齐按钮后"));
}

// ---------------------------------------------------------------------------
// C. 错 hash 拒绝；正确 hash 创建独立实例（全部条目勾选，不依赖本地取消勾选）。
// ---------------------------------------------------------------------------
void PackRecoveryTest::wrongHashIsRejectedAndCorrectHashCreatesIndependentInstance()
{
    PaneEnv env;
    QString why;
    QVERIFY2(env.load(QStringLiteral("恢复测试包"), &why), qPrintable(why));

    // 先放一个原有实例，验证导入创建独立实例且不改动原有内容。
    InstanceStore store;
    QString createError;
    InstanceRequest request;
    request.versionDirectory = env.g.version;
    request.name = QStringLiteral("原有实例");
    request.javaExecutable = env.g.java;
    request.group = QStringLiteral("测试");
    request.icon = QStringLiteral("applications-games");
    const GameInstance original = store.create(request, &createError);
    QVERIFY2(original.isValid(), qPrintable(createError));
    QVERIFY2(writeFile(original.directory + QStringLiteral("/config/keep.toml"), QByteArrayLiteral("keep-original")), "无法写入原有实例配置");
    QVERIFY2(writeFile(original.directory + QStringLiteral("/saves/world/level.dat"), QByteArrayLiteral("original-world")), "无法写入原有实例存档");

    QVERIFY2(inspectPack(env, &why), qPrintable(why));
    QVERIFY2(waitEntries(env), "预览条目未在 QML 中呈现");
    const QVariantList entries = env.controller.entries();
    const int remote = entryIndex(entries, kRemotePath);
    QVERIFY2(remote >= 0, "预览缺少远程 CurseForge 模组");
    dumpState(env, QStringLiteral("C: 预览完成"));

    // 第一次导入：无 key → 远程必需模组缺件；此时不应创建实例。
    QVERIFY2(click(findDeep(env.root, QStringLiteral("packImportButton"))), "无法点击「开始导入」");
    QVERIFY2(waitIdle(env.controller), "无 key 导入等待超时");
    QVERIFY2(env.controller.error().contains(QStringLiteral("1 个文件未能取得")), qPrintable(env.controller.error()));
    QTRY_COMPARE(textOf(env.root, stateName(remote)), QStringLiteral("缺件"));
    QVERIFY2(!hasInstanceNamed(env.pack.name), "缺件时不应创建实例");
    dumpState(env, QStringLiteral("C: 无 key 缺件后"));

    // 通过 QML applyReplacement（FileDialog.onAccepted 的处理函数）选择错误内容、但大小一致的文件。
    // 清单声明的 SHA-256 与正确文件一致；错文件必须被真实控制器在准备阶段拒绝。
    QVERIFY2(applyReplacement(env, remote, env.pack.wrongFile), "调用 QML applyReplacement（错文件）失败");
    QTRY_COMPARE(textOf(env.root, stateName(remote)), QStringLiteral("已补齐"));
    QTRY_VERIFY(enabledOf(env.root, QStringLiteral("packImportButton")));
    dumpState(env, QStringLiteral("C: 选择错 hash 文件后"));
    QVERIFY2(click(findDeep(env.root, QStringLiteral("packImportButton"))), "错 hash 后无法点击「开始导入」");
    QVERIFY2(waitIdle(env.controller), "错 hash 导入等待超时");
    dumpState(env, QStringLiteral("C: 错 hash 导入失败后"));
    const QVariantMap rejected = entryFor(env.controller, kRemotePath);
    QVERIFY2(rejected.value(QStringLiteral("missing")).toBool(), "错 hash 拒绝后远程模组应重新标记缺件");
    QVERIFY2(rejected.value(QStringLiteral("selected")).toBool(), "错 hash 拒绝后缺件项仍应保持勾选");
    QVERIFY2(rejected.value(QStringLiteral("error")).toString().contains(QStringLiteral("SHA-256 校验失败")),
             qPrintable(QStringLiteral("错 hash 应被 SHA-256 校验拒绝：") + rejected.value(QStringLiteral("error")).toString()));
    QVERIFY2(env.controller.error().contains(QStringLiteral("1 个文件未能取得")), qPrintable(env.controller.error()));
    QTRY_COMPARE(textOf(env.root, stateName(remote)), QStringLiteral("缺件"));
    QVERIFY2(textOf(env.root, detailName(remote)).contains(QStringLiteral("SHA-256 校验失败")),
             qPrintable(QStringLiteral("界面缺件说明未展示 hash 校验失败：") + textOf(env.root, detailName(remote))));
    QVERIFY2(!hasInstanceNamed(env.pack.name), "错 hash 不应创建实例");
    QVERIFY2(shownOf(env.root, repairName(remote)), "错 hash 拒绝后缺件行应继续呈现补齐/更换按钮");
    QCOMPARE(textOf(env.root, repairName(remote)), QStringLiteral("更换文件…"));
    QVERIFY2(enabledOf(env.root, repairName(remote)), "错 hash 拒绝后补齐/更换按钮应可用");
    QVERIFY2(!enabledOf(env.root, QStringLiteral("packImportButton")), "错 hash 拒绝后尚未换成正确文件，不应允许继续导入");
    QVERIFY2(QFileInfo::exists(env.pack.correctFile), "错文件选择不应删除本地正确文件");
    QVERIFY2(readBytes(original.directory + QStringLiteral("/config/keep.toml")) == QByteArrayLiteral("keep-original"),
             "错 hash 不应改动原有实例");

    // 选择正确文件：应通过 SHA-256 校验并创建独立实例。
    QVERIFY2(applyReplacement(env, remote, env.pack.correctFile), "调用 QML applyReplacement（正确文件）失败");
    QTRY_COMPARE(textOf(env.root, stateName(remote)), QStringLiteral("已补齐"));
    QTRY_VERIFY(enabledOf(env.root, QStringLiteral("packImportButton")));
    dumpState(env, QStringLiteral("C: 选择正确文件后"));
    QSignalSpy importedSpy(&env.controller, &PackController::imported);
    QSignalSpy completedSpy(env.pane, SIGNAL(completed()));
    QVERIFY2(click(findDeep(env.root, QStringLiteral("packImportButton"))), "补齐后无法点击「开始导入」");
    QVERIFY2(waitIdle(env.controller), "正确补齐后的导入等待超时");
    dumpState(env, QStringLiteral("C: 正确补齐导入完成后"));
    QVERIFY2(env.controller.error().isEmpty(), qPrintable(QStringLiteral("正确补齐后导入失败：") + env.controller.error()));
    QTRY_COMPARE(importedSpy.count(), 1);
    QTRY_COMPARE(completedSpy.count(), 1);
    const QString importedId = importedSpy.at(0).at(0).toString();
    QVERIFY2(!importedId.isEmpty(), "导入成功信号未携带实例 ID");
    QTRY_COMPARE(env.pane->property("importedInstanceId").toString(), importedId);
    QTRY_COMPARE(textOf(env.root, QStringLiteral("packStatusText")), QStringLiteral("导入完成"));

    InstanceStore verify;
    QVERIFY(verify.load());
    const QList<GameInstance> all = verify.instances();
    QVERIFY2(all.size() >= 2, "导入后应有原有实例与新实例");
    int found = -1;
    for (int i = 0; i < all.size(); ++i) {
        if (all.at(i).name == env.pack.name)
            found = i;
    }
    QVERIFY2(found >= 0, "未找到导入创建的新实例");
    const GameInstance created = all.at(found);
    QVERIFY2(created.isValid(), "新实例记录无效");
    QCOMPARE(created.id, importedId);
    QVERIFY2(QFileInfo(created.directory).isDir(), "新实例目录不存在");
    QVERIFY2(created.directory != original.directory, "新实例应使用独立目录，而非复用原有实例目录");
    QVERIFY2(created.directory != env.g.version, "新实例目录不应是游戏版本目录");
    QVERIFY2(created.directory.startsWith(gTempHome), "新实例应创建在临时 HOME 下，不接触真实目录");
    QVERIFY2(original.directory.startsWith(gTempHome), "原有实例应位于临时 HOME 下");
    qInfo().noquote() << QStringLiteral("C: 新实例 id=[%1] dir=[%2] 与原有实例目录不同=%3 新配置=[%4] 新模组=[%5] 原实例配置=[%6] 原实例存档=[%7] 原实例已写入新模组=%8")
                             .arg(created.id)
                             .arg(created.directory)
                             .arg(yn(created.directory != original.directory))
                             .arg(QString::fromUtf8(readBytes(created.directory + QStringLiteral("/config/example.toml"))).trimmed())
                             .arg(QString::fromUtf8(readBytes(created.directory + QStringLiteral("/mods/remote-mod.jar"))))
                             .arg(QString::fromUtf8(readBytes(original.directory + QStringLiteral("/config/keep.toml"))).trimmed())
                             .arg(QString::fromUtf8(readBytes(original.directory + QStringLiteral("/saves/world/level.dat"))).trimmed())
                             .arg(yn(QFileInfo::exists(original.directory + QStringLiteral("/mods/remote-mod.jar"))));
    QCOMPARE(readBytes(created.directory + QStringLiteral("/config/example.toml")), env.pack.config);
    QCOMPARE(readBytes(created.directory + QStringLiteral("/mods/remote-mod.jar")), env.pack.correctMod);
    QCOMPARE(readBytes(original.directory + QStringLiteral("/config/keep.toml")), QByteArrayLiteral("keep-original"));
    QCOMPARE(readBytes(original.directory + QStringLiteral("/saves/world/level.dat")), QByteArrayLiteral("original-world"));
    QVERIFY2(!QFileInfo::exists(original.directory + QStringLiteral("/mods/remote-mod.jar")), "导入不应把新模组写进原有实例");
    QVERIFY2(readBytes(env.pack.archive).startsWith(QByteArray::fromHex("377abcaf271c")), "测试包应保持为 7z/LQJ 归档");
}

// ---------------------------------------------------------------------------
// D. 未勾选的本地存档不复制到新实例（先取消本地存档再补齐导入）。
// ---------------------------------------------------------------------------
void PackRecoveryTest::uncheckedLocalSavesAreNotCopiedAfterRepair()
{
    PaneEnv env;
    QString why;
    QVERIFY2(env.load(QStringLiteral("未选存档测试包"), &why), qPrintable(why));
    QVERIFY2(inspectPack(env, &why), qPrintable(why));
    QVERIFY2(waitEntries(env), "预览条目未在 QML 中呈现");
    const QVariantList entries = env.controller.entries();
    const int saves = entryIndex(entries, kSavesPath);
    const int remote = entryIndex(entries, kRemotePath);
    QVERIFY2(saves >= 0 && remote >= 0, "预览缺少本地存档或远程 CurseForge 模组");
    QVERIFY2(textOf(env.root, stateName(saves)) == QStringLiteral("包内文件"), "本地存档应在预览中标识为包内文件");

    // 本地存档来自包内：通过真实复选框取消勾选，后续导入不应复制它。
    QVERIFY2(enabledOf(env.root, checkName(saves)), "本地存档应可取消勾选");
    QVERIFY2(click(findDeep(env.root, checkName(saves))), "无法点击本地存档复选框");
    QTRY_VERIFY(!entryFor(env.controller, kSavesPath).value(QStringLiteral("selected")).toBool());
    QTRY_VERIFY(!checkedOf(env.root, checkName(saves)));
    dumpState(env, QStringLiteral("D: 取消本地存档后"));

    // 无 key 导入：远程必需模组缺件；未选中的本地存档应保持未选。
    QVERIFY2(click(findDeep(env.root, QStringLiteral("packImportButton"))), "无法点击「开始导入」");
    QVERIFY2(waitIdle(env.controller), "无 key 导入等待超时");
    QVERIFY2(env.controller.error().contains(QStringLiteral("1 个文件未能取得")), qPrintable(env.controller.error()));
    QTRY_COMPARE(textOf(env.root, stateName(remote)), QStringLiteral("缺件"));
    QVERIFY2(!entryFor(env.controller, kSavesPath).value(QStringLiteral("selected")).toBool(), "未选中的本地存档在导入失败后仍应保持未选");
    dumpState(env, QStringLiteral("D: 无 key 缺件后"));

    // 选择正确文件补齐并继续导入。
    QVERIFY2(applyReplacement(env, remote, env.pack.correctFile), "调用 QML applyReplacement（正确文件）失败");
    QTRY_COMPARE(textOf(env.root, stateName(remote)), QStringLiteral("已补齐"));
    QTRY_VERIFY(enabledOf(env.root, QStringLiteral("packImportButton")));
    dumpState(env, QStringLiteral("D: 补齐正确文件后"));
    QSignalSpy importedSpy(&env.controller, &PackController::imported);
    QVERIFY2(click(findDeep(env.root, QStringLiteral("packImportButton"))), "补齐后无法点击「开始导入」");
    QVERIFY2(waitIdle(env.controller), "导入等待超时");
    dumpState(env, QStringLiteral("D: 导入完成后"));
    QVERIFY2(env.controller.error().isEmpty(), qPrintable(QStringLiteral("正确补齐后导入失败：") + env.controller.error()));
    QTRY_COMPARE(importedSpy.count(), 1);

    InstanceStore verify;
    QVERIFY(verify.load());
    int found = -1;
    const QList<GameInstance> all = verify.instances();
    for (int i = 0; i < all.size(); ++i) {
        if (all.at(i).name == env.pack.name)
            found = i;
    }
    QVERIFY2(found >= 0, "未找到导入创建的新实例");
    const GameInstance created = all.at(found);
    QVERIFY2(created.isValid(), "新实例记录无效");
    QVERIFY2(QFileInfo(created.directory).isDir(), "新实例目录不存在");
    const bool savesCopied = QFileInfo::exists(created.directory + QStringLiteral("/saves/world/level.dat"));
    qInfo().noquote() << QStringLiteral("D: 新实例 id=[%1] dir=[%2] 配置=[%3] 模组=[%4] 未选存档已复制=%5（期望 false）")
                             .arg(created.id)
                             .arg(created.directory)
                             .arg(QString::fromUtf8(readBytes(created.directory + QStringLiteral("/config/example.toml"))).trimmed())
                             .arg(QString::fromUtf8(readBytes(created.directory + QStringLiteral("/mods/remote-mod.jar"))))
                             .arg(yn(savesCopied));
    QCOMPARE(readBytes(created.directory + QStringLiteral("/config/example.toml")), env.pack.config);
    QCOMPARE(readBytes(created.directory + QStringLiteral("/mods/remote-mod.jar")), env.pack.correctMod);
    QVERIFY2(!savesCopied, "未勾选的本地存档不应复制到新实例");
    QVERIFY2(readBytes(env.pack.archive).startsWith(QByteArray::fromHex("377abcaf271c")), "测试包应保持为 7z/LQJ 归档");
}

// 组件导入（真实 PackController + PackImportPane.qml）：
//  - 随包补丁在预览里标为「随包补丁」，不提示手选；未随包的补丁/替换/OptiFine 标为「待补齐」，
//    直接显示「补齐文件…」，必须补齐才能开始导入，且不能取消勾选、不提示取消勾选跳过；
//  - 选择错误文件（错 hash / 错误 OptiFine 构建）由真实控制器在准备阶段拒绝，保留缺件原因，
//    不创建实例；换成正确文件后导入成功，组件方案（含随包补丁）写入实例索引与缓存。
void PackRecoveryTest::componentsNeedManualFilesAndImportWithPlan()
{
    PaneEnv env;
    QString why;
    ComponentPackPaths cp;
    QVERIFY2(makeComponentPack(env.g, QStringLiteral("组件恢复包"), &cp, &why), qPrintable(why));
    env.pack.name = cp.name;
    env.pack.archive = cp.archive;
    QVERIFY2(installOptiFineProfile(env.g), "无法准备已安装的 OptiFine 夹具");
    QVERIFY2(env.openPane(&why), qPrintable(why));
    QObject *field = findDeep(env.root, QStringLiteral("packSourceField"));
    QVERIFY2(field, "找不到整合包来源输入框");
    field->setProperty("text", cp.archive);
    QObject *inspect = findDeep(env.root, QStringLiteral("packInspectButton"));
    QVERIFY2(inspect && click(inspect), "检查整合包按钮不可用");
    QVERIFY2(waitIdle(env.controller), "读取组件整合包超时");
    QVERIFY2(env.controller.error().isEmpty(), qPrintable(env.controller.error()));
    QVERIFY2(waitEntries(env, 15000), "预览条目未在 QML 中呈现");
    const QVariantList entries = env.controller.entries();
    QCOMPARE(entries.size(), 5);
    auto findEntry = [](const QVariantList &list, const QString &kind, const QString &title, const QString &path) {
        for (int i = 0; i < list.size(); ++i) {
            const auto row = list.at(i).toMap();
            if (row.value(QStringLiteral("componentKind")).toString() != kind) continue;
            if (!title.isEmpty() && row.value(QStringLiteral("title")).toString() != title) continue;
            if (!path.isEmpty() && row.value(QStringLiteral("path")).toString() != path) continue;
            return i;
        }
        return -1;
    };
    const int alpha = findEntry(entries, QStringLiteral("patch"), QString(),
                                QStringLiteral(".lqj-patches/") + cp.hashAlpha + QStringLiteral(".jar"));
    const int beta = findEntry(entries, QStringLiteral("patch"), QStringLiteral("beta.jar"), QString());
    const int repl = findEntry(entries, QStringLiteral("replacement"), QStringLiteral("client-repl.jar"), QString());
    const int opti = findEntry(entries, QStringLiteral("optifine"), QStringLiteral("OptiFine HD U I6 安装包"), QString());
    QVERIFY2(alpha >= 0 && beta >= 0 && repl >= 0 && opti >= 0, "预览缺少组件条目");
    QCOMPARE(entries.at(alpha).toMap().value(QStringLiteral("local")).toBool(), true);
    QCOMPARE(entries.at(alpha).toMap().value(QStringLiteral("selected")).toBool(), true);
    QCOMPARE(entries.at(beta).toMap().value(QStringLiteral("local")).toBool(), false);
    QCOMPARE(entries.at(beta).toMap().value(QStringLiteral("required")).toBool(), true);
    dumpState(env, QStringLiteral("E: 组件预览"));

    // 随包补丁：标为随包补丁、可取消勾选（禁用）；说明它不会当普通文件复制。
    QTRY_COMPARE(textOf(env.root, stateName(alpha)), QStringLiteral("随包补丁"));
    QVERIFY2(textOf(env.root, detailName(alpha)).contains(QStringLiteral("随包核心补丁")),
             qPrintable(textOf(env.root, detailName(alpha))));
    QVERIFY2(enabledOf(env.root, checkName(alpha)), "随包补丁应可取消勾选以禁用");
    QVERIFY2(checkedOf(env.root, checkName(alpha)), "随包补丁默认应勾选（启用）");

    // 未随包组件：预览即显示待补齐与「补齐文件…」，必须补齐前不能开始导入；不能取消勾选。
    for (int index : {beta, repl, opti}) {
        QTRY_COMPARE(textOf(env.root, stateName(index)), QStringLiteral("待补齐"));
        QVERIFY2(!enabledOf(env.root, checkName(index)), "未随包组件必须补齐，不能取消勾选");
        QVERIFY2(checkedOf(env.root, checkName(index)), "未随包组件初始应勾选");
        QObject *repair = waitForObject(env.root, repairName(index));
        QVERIFY2(repair, "未随包组件行未呈现补齐按钮");
        QVERIFY2(shownOf(env.root, repairName(index)), "未随包组件的补齐按钮应可见");
        QVERIFY2(enabledOf(env.root, repairName(index)), "未随包组件的补齐按钮应可用");
        QCOMPARE(textOf(env.root, repairName(index)), QStringLiteral("补齐文件…"));
        QVERIFY2(!textOf(env.root, detailName(index)).contains(QStringLiteral("取消勾选")),
                 qPrintable(QStringLiteral("版本组件缺件不能提示取消勾选跳过：") + textOf(env.root, detailName(index))));
    }
    QVERIFY2(textOf(env.root, detailName(beta)).contains(QStringLiteral("SHA-256")),
             qPrintable(textOf(env.root, detailName(beta))));
    QVERIFY2(textOf(env.root, detailName(repl)).contains(QStringLiteral("客户端替换")),
             qPrintable(textOf(env.root, detailName(repl))));
    QVERIFY2(textOf(env.root, detailName(opti)).contains(QStringLiteral("OptiFine 安装包")),
             qPrintable(textOf(env.root, detailName(opti))));
    QVERIFY2(!enabledOf(env.root, QStringLiteral("packImportButton")), "组件未补齐前不应允许开始导入");
    QVERIFY2(textOf(env.root, QStringLiteral("packSelectionHint")).contains(QStringLiteral("版本组件")),
             qPrintable(textOf(env.root, QStringLiteral("packSelectionHint"))));

    // 选择错误文件：预览先显示已补齐并允许点导入，真实控制器在准备阶段拒绝。
    QVERIFY2(applyReplacement(env, beta, cp.wrongPatchJar), "选择错误补丁文件失败");
    QVERIFY2(applyReplacement(env, repl, cp.wrongReplacementJar), "选择错误替换文件失败");
    QVERIFY2(applyReplacement(env, opti, cp.wrongOptiFineInstaller), "选择错误 OptiFine 文件失败");
    QTRY_COMPARE(textOf(env.root, stateName(beta)), QStringLiteral("已补齐"));
    QTRY_COMPARE(textOf(env.root, stateName(repl)), QStringLiteral("已补齐"));
    QTRY_COMPARE(textOf(env.root, stateName(opti)), QStringLiteral("已补齐"));
    QTRY_VERIFY(enabledOf(env.root, QStringLiteral("packImportButton")));
    dumpState(env, QStringLiteral("E: 选择错误组件文件后"));
    QVERIFY2(click(findDeep(env.root, QStringLiteral("packImportButton"))), "错误文件后无法点击「开始导入」");
    QVERIFY2(waitIdle(env.controller), "错误组件文件导入等待超时");
    dumpState(env, QStringLiteral("E: 错误组件文件导入失败后"));
    QVERIFY2(env.controller.error().contains(QStringLiteral("3 个文件未能取得")), qPrintable(env.controller.error()));
    QVERIFY2(env.controller.error().contains(QStringLiteral("手动补齐")), qPrintable(env.controller.error()));
    QVERIFY2(!env.controller.error().contains(QStringLiteral("找不到游戏版本目录")), qPrintable(env.controller.error()));
    const QVariantList afterFail = env.controller.entries();
    QCOMPARE(afterFail.size(), 5);
    QVERIFY2(afterFail.at(beta).toMap().value(QStringLiteral("missing")).toBool(), "错误补丁应标记缺件");
    QVERIFY2(afterFail.at(repl).toMap().value(QStringLiteral("missing")).toBool(), "错误替换应标记缺件");
    QVERIFY2(afterFail.at(opti).toMap().value(QStringLiteral("missing")).toBool(), "错误 OptiFine 应标记缺件");
    QVERIFY2(afterFail.at(beta).toMap().value(QStringLiteral("error")).toString().contains(QStringLiteral("SHA-256 校验失败")),
             qPrintable(afterFail.at(beta).toMap().value(QStringLiteral("error")).toString()));
    QVERIFY2(afterFail.at(repl).toMap().value(QStringLiteral("error")).toString().contains(QStringLiteral("SHA-256 校验失败")),
             qPrintable(afterFail.at(repl).toMap().value(QStringLiteral("error")).toString()));
    QVERIFY2(afterFail.at(opti).toMap().value(QStringLiteral("error")).toString().contains(QStringLiteral("不匹配")),
             qPrintable(afterFail.at(opti).toMap().value(QStringLiteral("error")).toString()));
    for (int index : {beta, repl, opti}) {
        QTRY_COMPARE(textOf(env.root, stateName(index)), QStringLiteral("缺件"));
        QVERIFY2(shownOf(env.root, repairName(index)), "校验失败后组件行应继续呈现补齐/更换按钮");
        QCOMPARE(textOf(env.root, repairName(index)), QStringLiteral("更换文件…"));
        QVERIFY2(enabledOf(env.root, repairName(index)), "校验失败后组件行补齐按钮应可用");
        QVERIFY2(!textOf(env.root, detailName(index)).contains(QStringLiteral("取消勾选")),
                 qPrintable(QStringLiteral("版本组件缺件不能提示取消勾选跳过：") + textOf(env.root, detailName(index))));
    }
    QVERIFY2(textOf(env.root, detailName(beta)).contains(QStringLiteral("SHA-256 校验失败")),
             qPrintable(textOf(env.root, detailName(beta))));
    QVERIFY2(textOf(env.root, detailName(opti)).contains(QStringLiteral("不匹配")),
             qPrintable(textOf(env.root, detailName(opti))));
    QVERIFY2(!enabledOf(env.root, QStringLiteral("packImportButton")), "错件未更换前不应允许继续导入");
    QVERIFY2(!hasInstanceNamed(cp.name), "校验失败不应创建实例");

    // 重新选择正确文件：通过真实校验并创建独立实例，组件方案写入实例索引。
    QVERIFY2(applyReplacement(env, beta, cp.manualPatchJar), "选择正确补丁文件失败");
    QVERIFY2(applyReplacement(env, repl, cp.replacementJar), "选择正确替换文件失败");
    QVERIFY2(applyReplacement(env, opti, cp.optiFineInstaller), "选择正确 OptiFine 文件失败");
    QTRY_COMPARE(textOf(env.root, stateName(beta)), QStringLiteral("已补齐"));
    QTRY_COMPARE(textOf(env.root, stateName(repl)), QStringLiteral("已补齐"));
    QTRY_COMPARE(textOf(env.root, stateName(opti)), QStringLiteral("已补齐"));
    QTRY_VERIFY(enabledOf(env.root, QStringLiteral("packImportButton")));
    QSignalSpy importedSpy(&env.controller, &PackController::imported);
    QVERIFY2(click(findDeep(env.root, QStringLiteral("packImportButton"))), "补齐后无法点击「开始导入」");
    QVERIFY2(waitIdle(env.controller), "组件补齐后的导入等待超时");
    dumpState(env, QStringLiteral("E: 组件补齐导入完成后"));
    QVERIFY2(env.controller.error().isEmpty(), qPrintable(QStringLiteral("补齐正确组件后导入失败：") + env.controller.error()));
    QTRY_COMPARE(importedSpy.count(), 1);
    const QString importedId = importedSpy.at(0).at(0).toString();
    QVERIFY2(!importedId.isEmpty(), "导入成功信号未携带实例 ID");
    QTRY_COMPARE(env.pane->property("importedInstanceId").toString(), importedId);
    QTRY_COMPARE(textOf(env.root, QStringLiteral("packStatusText")), QStringLiteral("导入完成"));

    InstanceStore verify;
    QVERIFY(verify.load());
    const GameInstance created = verify.instance(importedId);
    QVERIFY2(created.isValid(), "未找到导入创建的新实例");
    QCOMPARE(created.name, cp.name);
    QCOMPARE(created.versionDirectory, env.g.game + QStringLiteral("/versions/1.20.1-OptiFine_HD_U_I6"));
    QCOMPARE(created.components.minecraft, QStringLiteral("1.20.1"));
    QCOMPARE(created.components.loader, QStringLiteral("none"));
    QCOMPARE(created.components.patches.size(), 2);
    QCOMPARE(created.components.patches.at(0).hash, cp.hashAlpha);
    QCOMPARE(created.components.patches.at(0).name, QStringLiteral("alpha.jar"));
    QVERIFY(created.components.patches.at(0).enabled);
    QCOMPARE(created.components.patches.at(1).hash, cp.hashBeta);
    QCOMPARE(created.components.patches.at(1).name, QStringLiteral("beta.jar"));
    QVERIFY(created.components.patches.at(1).enabled);
    QCOMPARE(created.components.replacement, cp.hashReplacement);
    QCOMPARE(created.components.replacementName, QStringLiteral("client-repl.jar"));
    QVERIFY(created.components.replacementEnabled);
    QCOMPARE(created.components.optiFine, QStringLiteral("HD_U_I6"));
    QVERIFY(created.components.optiFineMod.isEmpty());
    QVERIFY(created.components.optiFineHash.isEmpty());
    QVERIFY(QFileInfo::exists(created.directory + QStringLiteral("/.launcher/components/blobs/") + cp.hashAlpha + QStringLiteral(".jar")));
    QVERIFY(QFileInfo::exists(created.directory + QStringLiteral("/.launcher/components/blobs/") + cp.hashBeta + QStringLiteral(".jar")));
    QVERIFY(QFileInfo::exists(created.directory + QStringLiteral("/.launcher/components/blobs/") + cp.hashReplacement + QStringLiteral(".jar")));
    QVERIFY(!QFileInfo::exists(created.directory + QStringLiteral("/.lqj-patches")));
    QVERIFY(QDir(created.directory + QStringLiteral("/mods")).entryList(QDir::Files).isEmpty());
    QCOMPARE(readBytes(created.directory + QStringLiteral("/config/example.toml")), cp.config);
}


} // namespace

int main(int argc, char **argv)
{
    // 在任何 QStandardPaths / QDir::home() 调用之前隔离 HOME 与 XDG 目录，避免接触真实实例与账号。
    QTemporaryDir home;
    if (!home.isValid()) {
        fprintf(stderr, "tst_packrecovery: 无法创建临时 HOME\n");
        return 2;
    }
    const QString homePath = home.path();
    gTempHome = homePath;
    QDir().mkpath(homePath + QStringLiteral("/share"));
    QDir().mkpath(homePath + QStringLiteral("/config"));
    QDir().mkpath(homePath + QStringLiteral("/cache"));
    qputenv("HOME", homePath.toUtf8());
    qputenv("XDG_DATA_HOME", (homePath + QStringLiteral("/share")).toUtf8());
    qputenv("XDG_CONFIG_HOME", (homePath + QStringLiteral("/config")).toUtf8());
    qputenv("XDG_CACHE_HOME", (homePath + QStringLiteral("/cache")).toUtf8());
    qputenv("XDG_STATE_HOME", (homePath + QStringLiteral("/state")).toUtf8());
    qunsetenv("CURSEFORGE_API_KEY");
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "offscreen");
    if (qEnvironmentVariableIsEmpty("QT_QUICK_BACKEND"))
        qputenv("QT_QUICK_BACKEND", "software");
    QGuiApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("packrecovery"));
    QCoreApplication::setApplicationName(QStringLiteral("packrecovery-test"));
    PackRecoveryTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_packrecovery.moc"

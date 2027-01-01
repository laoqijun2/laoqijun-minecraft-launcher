#include "instancefiles.h"

#include "i18n.h"
#include "instances.h"

#include <QBuffer>
#include <QClipboard>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImageReader>
#include <QSaveFile>
#include <QSet>
#include <QStringList>

#include <algorithm>
#include <cstring>
#include <zlib.h>

namespace {

constexpr qint64 kDefaultLogBytes = 512 * 1024;
constexpr qint64 kMaxLogBytes = 4 * 1024 * 1024;
constexpr qint64 kMaxCompressedLogBytes = 64 * 1024 * 1024;
constexpr qint64 kMaxInflatedBytes = 32 * 1024 * 1024;
constexpr qint64 kMaxNbtBytes = 8 * 1024 * 1024;
constexpr int kMaxServerIconBytes = 60000;
constexpr int kMaxServerTextLength = 512;

const QString kDisabledSuffix = QStringLiteral(".disabled");

using ErrorText = instancefiles_detail::ErrorText;

// 稳定键错误：保存键与原始参数（路径 / 文件名 / 计数 / 系统诊断），渲染时才按当前语言替换。
ErrorText keyed(const char *key, const QVariantList &args = QVariantList())
{
    return ErrorText(i18n::message(key, args));
}

void assignError(ErrorText *error, const ErrorText &text)
{
    if (error) *error = text;
}

QString localFromVariant(const QVariant &value)
{
    if (value.metaType() == QMetaType::fromType<QUrl>()) return value.toUrl().toLocalFile();
    const QString text = value.toString();
    if (text.startsWith(QStringLiteral("file:"), Qt::CaseInsensitive)) {
        const QUrl url(text);
        return url.isLocalFile() ? url.toLocalFile() : QString();
    }
    return text;
}

QString localFromString(const QString &value)
{
    if (value.startsWith(QStringLiteral("file:"), Qt::CaseInsensitive)) {
        const QUrl url(value);
        return url.isLocalFile() ? url.toLocalFile() : QString();
    }
    return value;
}

QString fileUrl(const QString &path)
{
    return QUrl::fromLocalFile(path).toString();
}

QString stripDisabled(const QString &name)
{
    if (name.endsWith(kDisabledSuffix, Qt::CaseInsensitive))
        return name.left(name.size() - kDisabledSuffix.size());
    return name;
}

// 相对实例目录的安全路径：只接受 a、a/b 形式；拒绝绝对路径、反斜杠、空字节、`.` 与 `..`。
bool cleanRelative(const QString &relative, QString *clean)
{
    if (relative.contains(QChar()) || relative.contains(QLatin1Char('\\'))) return false;
    if (relative.startsWith(QLatin1Char('/')) || QDir::isAbsolutePath(relative)) return false;
    if (relative.isEmpty() || relative == QStringLiteral(".")) {
        *clean = QString();
        return true;
    }
    const QStringList parts = relative.split(QLatin1Char('/'));
    for (const QString &part : parts) {
        if (part.isEmpty() || part == QStringLiteral(".") || part == QStringLiteral("..")) return false;
    }
    *clean = parts.join(QLatin1Char('/'));
    return true;
}

// 解析一个必须已存在的实例内路径：逐段检查符号链接与规范化结果，最后一段同样不允许是符号链接。
bool resolveExistingPath(const QString &root, const QString &relative, QString *absolute, ErrorText *error)
{
    QString clean;
    if (!cleanRelative(relative, &clean)) { assignError(error, keyed("imports.files.error.invalid_path")); return false; }
    if (clean.isEmpty()) { *absolute = root; return true; }
    QString current = root;
    const QStringList parts = clean.split(QLatin1Char('/'));
    for (const QString &part : parts) {
        current += QLatin1Char('/') + part;
        const QFileInfo info(current);
        if (info.isSymLink()) { assignError(error, keyed("imports.files.error.symlink_denied")); return false; }
        if (!info.exists()) { assignError(error, keyed("imports.files.error.entry_missing", {part})); return false; }
        const QString canonical = info.canonicalFilePath();
        if (canonical.isEmpty() || !(canonical == root || canonical.startsWith(root + QLatin1Char('/')))) {
            assignError(error, keyed("imports.files.error.path_outside_instance"));
            return false;
        }
    }
    *absolute = current;
    return true;
}

// 解析一个将要写入的实例内路径：父目录必须存在且真实位于实例内，路径各段都不能是符号链接。
bool resolveTargetPath(const QString &root, const QString &relative, QString *absolute, ErrorText *error)
{
    QString clean;
    if (!cleanRelative(relative, &clean) || clean.isEmpty()) { assignError(error, keyed("imports.files.error.invalid_path")); return false; }
    const QStringList parts = clean.split(QLatin1Char('/'));
    QString current = root;
    for (int i = 0; i < parts.size(); ++i) {
        current += QLatin1Char('/') + parts.at(i);
        const QFileInfo info(current);
        if (info.isSymLink()) { assignError(error, keyed("imports.files.error.symlink_denied")); return false; }
        if (i + 1 < parts.size()) {
            if (!info.exists()) { assignError(error, keyed("imports.files.error.directory_missing", {parts.at(i)})); return false; }
            if (!info.isDir()) { assignError(error, keyed("imports.files.error.not_directory", {parts.at(i)})); return false; }
            if (info.canonicalFilePath() != current) { assignError(error, keyed("imports.files.error.path_outside_instance")); return false; }
        }
    }
    *absolute = current;
    return true;
}

bool editableFolder(const QString &folder)
{
    return folder == QStringLiteral("mods") || folder == QStringLiteral("resourcepacks")
        || folder == QStringLiteral("shaderpacks");
}

bool packFolder(const QString &folder)
{
    return folder == QStringLiteral("resourcepacks") || folder == QStringLiteral("shaderpacks");
}

bool removableFolder(const QString &folder)
{
    return editableFolder(folder) || folder == QStringLiteral("saves")
        || folder == QStringLiteral("screenshots");
}

bool readWholeFile(const QString &path, qint64 limit, QByteArray *out, ErrorText *error)
{
    const QFileInfo info(path);
    if (info.isSymLink() || !info.isFile()) { assignError(error, keyed("imports.files.error.not_regular_file")); return false; }
    if (info.size() > limit) { assignError(error, keyed("imports.files.error.file_too_large")); return false; }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        assignError(error, keyed("imports.files.error.read_file_failed", {file.errorString()}));
        return false;
    }
    *out = file.readAll();
    if (file.error() != QFile::NoError) {
        assignError(error, keyed("imports.files.error.read_failed", {file.errorString()}));
        return false;
    }
    return true;
}

// 先写到目标目录内的临时文件，成功后再原子替换；避免复制中断时留下半个文件或丢掉旧文件。
bool copyFileAtomic(const QString &source, const QString &target, ErrorText *error)
{
    QFile input(source);
    if (!input.open(QIODevice::ReadOnly)) {
        assignError(error, keyed("imports.files.error.source_open_failed", {source}));
        return false;
    }
    QSaveFile output(target);
    if (!output.open(QIODevice::WriteOnly)) {
        assignError(error, keyed("imports.files.error.target_open_failed", {output.errorString()}));
        return false;
    }
    char buffer[65536];
    for (;;) {
        const qint64 got = input.read(buffer, sizeof(buffer));
        if (got < 0) {
            output.cancelWriting();
            assignError(error, keyed("imports.files.error.source_read_failed", {source}));
            return false;
        }
        if (got == 0) break;
        if (output.write(buffer, got) != got) {
            output.cancelWriting();
            assignError(error, keyed("imports.files.error.target_write_failed", {output.errorString()}));
            return false;
        }
    }
    input.close();
    if (!output.commit()) {
        assignError(error, keyed("imports.files.error.target_commit_failed", {output.errorString()}));
        return false;
    }
    return true;
}

// 递归复制目录：跳过符号链接（不把实例外的内容带进来），保留目录结构。
bool copyTree(const QString &sourceRoot, const QString &targetRoot, ErrorText *error)
{
    QDirIterator iterator(sourceRoot,
                          QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
                          QDirIterator::Subdirectories);
    const QDir base(sourceRoot);
    while (iterator.hasNext()) {
        iterator.next();
        const QFileInfo info = iterator.fileInfo();
        if (info.isSymLink()) continue;
        const QString relative = base.relativeFilePath(info.absoluteFilePath());
        if (relative.isEmpty() || relative.startsWith(QStringLiteral(".."))) continue;
        const QString target = targetRoot + QLatin1Char('/') + relative;
        if (info.isDir()) {
            if (!QDir().mkpath(target)) {
                assignError(error, keyed("imports.files.error.create_dir_failed", {relative}));
                return false;
            }
        } else if (info.isFile()) {
            if (!QDir().mkpath(QFileInfo(target).absolutePath())) {
                assignError(error, keyed("imports.files.error.create_dir_failed", {QFileInfo(relative).path()}));
                return false;
            }
            if (!copyFileAtomic(info.absoluteFilePath(), target, error)) return false;
        }
    }
    return true;
}

// ---- gzip：历史日志压缩；旧版 gzip servers.dat 兼容读取（新写入一律为 raw NBT） ----

bool gzipInflate(const QByteArray &input, QByteArray *output, qint64 limit, ErrorText *error)
{
    z_stream stream{};
    if (inflateInit2(&stream, 15 + 16) != Z_OK) { assignError(error, keyed("imports.files.gzip.unavailable")); return false; }
    stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(input.constData()));
    stream.avail_in = static_cast<uInt>(input.size());
    output->clear();
    char buffer[16384];
    int status = Z_OK;
    for (;;) {
        stream.next_out = reinterpret_cast<Bytef *>(buffer);
        stream.avail_out = sizeof(buffer);
        status = inflate(&stream, Z_NO_FLUSH);
        if (status != Z_OK && status != Z_STREAM_END) {
            inflateEnd(&stream);
            assignError(error, keyed("imports.files.gzip.corrupt"));
            return false;
        }
        const qint64 produced = static_cast<qint64>(sizeof(buffer) - stream.avail_out);
        if (output->size() + produced > limit) {
            inflateEnd(&stream);
            assignError(error, keyed("imports.files.gzip.too_large"));
            return false;
        }
        output->append(buffer, static_cast<int>(produced));
        if (status == Z_STREAM_END) break;
        if (stream.avail_in == 0 && produced == 0) {
            inflateEnd(&stream);
            assignError(error, keyed("imports.files.gzip.truncated"));
            return false;
        }
    }
    inflateEnd(&stream);
    return true;
}

// ---- NBT：servers.dat 使用的结构，字符串按 Java 的 modified UTF-8 编解码；未知字段与隐藏条目保留原始字节 ----

struct NbtValue {
    quint8 type = 0;
    qint64 integer = 0;
    double real = 0;
    QByteArray bytes;
    QString text;
    QList<NbtValue> items;
    QList<QPair<QString, NbtValue>> fields;
    // 作为 compound 字段时保存完整原始字节（类型 + 名称 + 负载）；根节点保存根类型与根名。
    QByteArray raw;
};

QString fromModifiedUtf8(const QByteArray &bytes)
{
    QString out;
    out.reserve(bytes.size());
    const int size = bytes.size();
    int i = 0;
    while (i < size) {
        const uchar first = static_cast<uchar>(bytes.at(i));
        if (first < 0x80) { out.append(QChar(first)); ++i; continue; }
        int extra = 0;
        uint code = 0;
        if ((first & 0xE0) == 0xC0) { extra = 1; code = first & 0x1F; }
        else if ((first & 0xF0) == 0xE0) { extra = 2; code = first & 0x0F; }
        else if ((first & 0xF8) == 0xF0) { extra = 3; code = first & 0x07; }
        else { out.append(QChar(0xFFFD)); ++i; continue; }
        if (i + extra >= size) { out.append(QChar(0xFFFD)); break; }
        bool valid = true;
        for (int k = 1; k <= extra; ++k) {
            const uchar next = static_cast<uchar>(bytes.at(i + k));
            if ((next & 0xC0) != 0x80) { valid = false; break; }
            code = (code << 6) | (next & 0x3F);
        }
        if (!valid) { out.append(QChar(0xFFFD)); ++i; continue; }
        i += extra + 1;
        if (extra == 3) {
            if (code > 0x10FFFF) { out.append(QChar(0xFFFD)); continue; }
            const uint adjusted = code - 0x10000;
            out.append(QChar(static_cast<ushort>(0xD800 + (adjusted >> 10))));
            out.append(QChar(static_cast<ushort>(0xDC00 + (adjusted & 0x3FF))));
        } else {
            // MUTF-8 的代理对由两个 3 字节序列组成，逐个 UTF-16 码元追加即可还原。
            out.append(QChar(static_cast<ushort>(code)));
        }
    }
    return out;
}

QByteArray toModifiedUtf8(const QString &text)
{
    QByteArray out;
    out.reserve(text.size() * 3);
    for (int i = 0; i < text.size(); ++i) {
        const ushort unit = text.at(i).unicode();
        if (unit >= 0x0001 && unit <= 0x007F) {
            out.append(static_cast<char>(unit));
        } else if (unit <= 0x07FF) {
            out.append(static_cast<char>(0xC0 | (unit >> 6)));
            out.append(static_cast<char>(0x80 | (unit & 0x3F)));
        } else {
            out.append(static_cast<char>(0xE0 | (unit >> 12)));
            out.append(static_cast<char>(0x80 | ((unit >> 6) & 0x3F)));
            out.append(static_cast<char>(0x80 | (unit & 0x3F)));
        }
    }
    return out;
}

class NbtReader {
public:
    explicit NbtReader(const QByteArray &data) : m_data(data) {}

    bool ok = true;
    int pos = 0;

    bool readRoot(NbtValue *root)
    {
        const int start = pos;
        const quint8 type = u8();
        if (!ok || type != 10) { ok = false; return false; }
        const QString name = text();
        if (!ok) return false;
        root->raw = m_data.mid(start, pos - start);
        Q_UNUSED(name)
        return readPayload(10, root, 0);
    }

private:
    bool need(qint64 count)
    {
        if (!ok) return false;
        if (count < 0 || pos + count > m_data.size()) { ok = false; return false; }
        return true;
    }
    quint8 u8()
    {
        if (!need(1)) return 0;
        return static_cast<quint8>(m_data.at(pos++));
    }
    quint16 u16()
    {
        if (!need(2)) return 0;
        const quint16 value = static_cast<quint16>((static_cast<quint8>(m_data.at(pos)) << 8)
                                                   | static_cast<quint8>(m_data.at(pos + 1)));
        pos += 2;
        return value;
    }
    quint32 u32()
    {
        if (!need(4)) return 0;
        quint32 value = 0;
        for (int i = 0; i < 4; ++i) value = (value << 8) | static_cast<quint8>(m_data.at(pos + i));
        pos += 4;
        return value;
    }
    quint64 u64()
    {
        if (!need(8)) return 0;
        quint64 value = 0;
        for (int i = 0; i < 8; ++i) value = (value << 8) | static_cast<quint8>(m_data.at(pos + i));
        pos += 8;
        return value;
    }
    QByteArray raw(qint64 count)
    {
        if (!need(count)) return QByteArray();
        const QByteArray out = m_data.mid(pos, static_cast<int>(count));
        pos += static_cast<int>(count);
        return out;
    }
    QString text()
    {
        const int length = u16();
        if (!ok) return QString();
        const QByteArray bytes = raw(length);
        if (!ok) return QString();
        return fromModifiedUtf8(bytes);
    }
    bool readPayload(quint8 type, NbtValue *value, int depth)
    {
        if (!ok) return false;
        if (depth > 64) { ok = false; return false; }
        value->type = type;
        switch (type) {
        case 1: value->integer = static_cast<qint8>(u8()); return ok;
        case 2: value->integer = static_cast<qint16>(u16()); return ok;
        case 3: value->integer = static_cast<qint32>(u32()); return ok;
        case 4: value->integer = static_cast<qint64>(u64()); return ok;
        case 5: {
            const quint32 bits = u32();
            float number = 0;
            std::memcpy(&number, &bits, sizeof(number));
            value->real = number;
            return ok;
        }
        case 6: {
            const quint64 bits = u64();
            double number = 0;
            std::memcpy(&number, &bits, sizeof(number));
            value->real = number;
            return ok;
        }
        case 7: {
            const qint32 length = static_cast<qint32>(u32());
            if (!ok || length < 0) { ok = false; return false; }
            value->bytes = raw(length);
            return ok;
        }
        case 8: value->text = text(); return ok;
        case 9: {
            const quint8 elementType = u8();
            const qint32 length = static_cast<qint32>(u32());
            if (!ok || length < 0) { ok = false; return false; }
            if (elementType == 0 && length > 0) { ok = false; return false; }
            if (elementType != 0 && length > m_data.size() - pos) { ok = false; return false; }
            for (int i = 0; i < length; ++i) {
                NbtValue item;
                if (!readPayload(elementType, &item, depth + 1)) return false;
                value->items.append(item);
            }
            return ok;
        }
        case 10: {
            for (;;) {
                const int fieldStart = pos;
                const quint8 childType = u8();
                if (!ok) return false;
                if (childType == 0) return true;
                const QString name = text();
                if (!ok) return false;
                NbtValue child;
                if (!readPayload(childType, &child, depth + 1)) return false;
                child.raw = m_data.mid(fieldStart, pos - fieldStart);
                value->fields.append(qMakePair(name, child));
            }
        }
        case 11: {
            const qint32 length = static_cast<qint32>(u32());
            if (!ok || length < 0 || static_cast<qint64>(length) * 4 > m_data.size() - pos) { ok = false; return false; }
            value->bytes = raw(static_cast<qint64>(length) * 4);
            return ok;
        }
        case 12: {
            const qint32 length = static_cast<qint32>(u32());
            if (!ok || length < 0 || static_cast<qint64>(length) * 8 > m_data.size() - pos) { ok = false; return false; }
            value->bytes = raw(static_cast<qint64>(length) * 8);
            return ok;
        }
        default: ok = false; return false;
        }
    }

    const QByteArray &m_data;
};

const NbtValue *findField(const NbtValue &compound, const QString &name)
{
    for (const auto &field : compound.fields) {
        if (field.first == name) return &field.second;
    }
    return nullptr;
}

// 只有能真正解码的图标才生成 data URL：损坏或截断的图标按无图标显示，
// 避免界面反复输出图片解码错误。
bool validServerIcon(const QString &icon)
{
    if (icon.isEmpty() || icon.size() > kMaxServerIconBytes) return false;
    const QByteArray raw = QByteArray::fromBase64(icon.toLatin1());
    // 合法图标（64×64 PNG）远大于 64 字节；短数据不必交给图片解码器，避免无谓的 libpng 报错。
    if (raw.size() < 64) return false;
    QBuffer buffer;
    buffer.setData(raw);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer);
    reader.setDecideFormatFromContent(true);
    return reader.canRead() && reader.size().isValid();
}

// 三态 acceptTextures：-1 缺失（游戏会询问）、0 拒绝、1 允许。
constexpr int kServerAcceptAsk = -1;

struct NbtField {
    QString name;
    QByteArray raw; // 完整字段字节（类型 + 名称 + 负载），写回时原样输出
};

struct ServerEntry {
    QString name;
    QString ip;
    QString icon;
    int acceptTextures = kServerAcceptAsk;
    bool hidden = false;
    QList<NbtField> fields; // 文件里该条目的全部字段（含未知字段），按原始顺序
};

// 解析后的 servers.dat：根前缀（类型与根名，通常为 0A 00 00）、根字段（含额外根字段）与全部条目（含隐藏项）。
struct ServersNbt {
    QByteArray rootPrefix;
    QList<NbtField> rootFields;
    QList<ServerEntry> entries;
};

bool numericNbtType(quint8 type)
{
    return type >= 1 && type <= 4;
}

bool parseServersNbt(const QByteArray &nbt, ServersNbt *out, ErrorText *error)
{
    NbtReader reader(nbt);
    NbtValue root;
    if (!reader.readRoot(&root)) {
        assignError(error, keyed("imports.files.servers.corrupt"));
        return false;
    }
    // 严格按单个根 compound 解析：根结束标记之后还有多余字节视为损坏，避免误覆盖无法确认的文件。
    if (reader.pos != nbt.size()) {
        assignError(error, keyed("imports.files.servers.corrupt"));
        return false;
    }
    out->rootPrefix = root.raw;
    out->rootFields.clear();
    out->entries.clear();
    const NbtValue *list = nullptr;
    for (const auto &field : root.fields) {
        out->rootFields.append(NbtField{field.first, field.second.raw});
        if (!list && field.first == QStringLiteral("servers")) list = &field.second;
    }
    if (!list) return true;
    if (list->type != 9) { assignError(error, keyed("imports.files.servers.list_invalid")); return false; }
    for (const NbtValue &item : list->items) {
        if (item.type != 10) { assignError(error, keyed("imports.files.servers.entry_invalid")); return false; }
        ServerEntry entry;
        entry.fields.reserve(item.fields.size());
        for (const auto &field : item.fields) entry.fields.append(NbtField{field.first, field.second.raw});
        if (const NbtValue *value = findField(item, QStringLiteral("name")); value && value->type == 8) entry.name = value->text;
        if (const NbtValue *value = findField(item, QStringLiteral("ip")); value && value->type == 8) entry.ip = value->text;
        if (const NbtValue *value = findField(item, QStringLiteral("icon")); value && value->type == 8) entry.icon = value->text;
        if (const NbtValue *value = findField(item, QStringLiteral("acceptTextures")); value) {
            if (numericNbtType(value->type)) entry.acceptTextures = value->integer != 0 ? 1 : 0;
        }
        if (const NbtValue *value = findField(item, QStringLiteral("hidden")); value && numericNbtType(value->type)) {
            entry.hidden = value->integer != 0;
        }
        out->entries.append(entry);
    }
    return true;
}

void appendBe16(QByteArray &out, quint16 value)
{
    out.append(static_cast<char>((value >> 8) & 0xFF));
    out.append(static_cast<char>(value & 0xFF));
}

void appendBe32(QByteArray &out, quint32 value)
{
    for (int shift = 24; shift >= 0; shift -= 8) out.append(static_cast<char>((value >> shift) & 0xFF));
}

void appendNbtString(QByteArray &out, const QString &text)
{
    const QByteArray utf = toModifiedUtf8(text);
    appendBe16(out, static_cast<quint16>(qMin<qsizetype>(utf.size(), 0xFFFF)));
    out.append(utf.left(0xFFFF));
}

void appendNbtStringField(QByteArray &out, const QString &name, const QString &value)
{
    out.append(static_cast<char>(8));
    appendNbtString(out, name);
    appendNbtString(out, value);
}

void appendNbtByteField(QByteArray &out, const QString &name, quint8 value)
{
    out.append(static_cast<char>(1));
    appendNbtString(out, name);
    out.append(static_cast<char>(value));
}

// 写回单个可见条目：已知字段按当前值重写，其余字段（hidden、acceptedCodeOfConduct、自定义未知字段）原样保留。
void appendEditableServerEntry(QByteArray &out, const ServerEntry &server)
{
    bool wroteName = false;
    bool wroteIp = false;
    bool wroteIcon = false;
    bool wroteAccept = false;
    for (const NbtField &field : server.fields) {
        if (field.name == QStringLiteral("name")) {
            appendNbtStringField(out, field.name, server.name);
            wroteName = true;
        } else if (field.name == QStringLiteral("ip")) {
            appendNbtStringField(out, field.name, server.ip);
            wroteIp = true;
        } else if (field.name == QStringLiteral("icon")) {
            wroteIcon = true;
            if (!server.icon.isEmpty()) appendNbtStringField(out, field.name, server.icon);
        } else if (field.name == QStringLiteral("acceptTextures")) {
            wroteAccept = true;
            if (server.acceptTextures != kServerAcceptAsk)
                appendNbtByteField(out, field.name, server.acceptTextures != 0 ? 1 : 0);
        } else {
            out.append(field.raw);
        }
    }
    if (!wroteName) appendNbtStringField(out, QStringLiteral("name"), server.name);
    if (!wroteIp) appendNbtStringField(out, QStringLiteral("ip"), server.ip);
    if (!wroteIcon && !server.icon.isEmpty()) appendNbtStringField(out, QStringLiteral("icon"), server.icon);
    if (!wroteAccept && server.acceptTextures != kServerAcceptAsk)
        appendNbtByteField(out, QStringLiteral("acceptTextures"), server.acceptTextures != 0 ? 1 : 0);
    out.append(static_cast<char>(0)); // 每个服务器 compound 的结束标记
}

// 隐藏条目不在界面显示，保存时整条按原始字节保留。
void appendPreservedServerEntry(QByteArray &out, const ServerEntry &server)
{
    for (const NbtField &field : server.fields) out.append(field.raw);
    out.append(static_cast<char>(0)); // 隐藏条目 compound 的结束标记
}

void appendServersListField(QByteArray &out, const QList<ServerEntry> &servers)
{
    out.append(static_cast<char>(9));
    appendNbtString(out, QStringLiteral("servers"));
    out.append(static_cast<char>(10));
    appendBe32(out, static_cast<quint32>(servers.size()));
    for (const ServerEntry &server : servers) {
        if (server.hidden) appendPreservedServerEntry(out, server);
        else appendEditableServerEntry(out, server);
    }
}

// 写回未压缩 raw NBT：保留已有文件的根前缀（通常 0A 00 00）、额外根字段与隐藏条目；没有旧文件时按 Java 版默认格式创建。
QByteArray buildServersNbt(const ServersNbt *existing, const QList<ServerEntry> &servers)
{
    QByteArray out = existing ? existing->rootPrefix : QByteArray("\x0a\x00\x00", 3);
    bool wroteServers = false;
    if (existing) {
        for (const NbtField &field : existing->rootFields) {
            if (field.name == QStringLiteral("servers")) {
                appendServersListField(out, servers);
                wroteServers = true;
            } else {
                out.append(field.raw);
            }
        }
    }
    if (!wroteServers) appendServersListField(out, servers);
    out.append(static_cast<char>(0)); // 根 compound 的结束标记
    return out;
}

int serverAcceptTexturesFromVariant(const QVariant &value)
{
    if (!value.isValid() || value.isNull()) return kServerAcceptAsk;
    if (value.metaType() == QMetaType::fromType<bool>()) return value.toBool() ? 1 : 0;
    bool ok = false;
    const int number = value.toInt(&ok);
    if (ok) return number > 0 ? 1 : (number == 0 ? 0 : kServerAcceptAsk);
    const QString text = value.toString().trimmed().toLower();
    if (text == QStringLiteral("true") || text == QStringLiteral("allow") || text == QStringLiteral("always")) return 1;
    if (text == QStringLiteral("false") || text == QStringLiteral("deny") || text == QStringLiteral("never")) return 0;
    return kServerAcceptAsk;
}

// 读取 servers.dat：Java 版写未压缩 raw NBT；旧版 gzip 兼容读取；校验失败返回 false 并说明原因。
bool loadServersNbtFile(const QString &path, ServersNbt *out, ErrorText *error)
{
    QByteArray fileBytes;
    if (!readWholeFile(path, kMaxNbtBytes, &fileBytes, error)) return false;
    QByteArray nbt;
    if (fileBytes.size() >= 2 && static_cast<uchar>(fileBytes.at(0)) == 0x1f
        && static_cast<uchar>(fileBytes.at(1)) == 0x8b) {
        ErrorText gzipError;
        if (!gzipInflate(fileBytes, &nbt, kMaxNbtBytes, &gzipError)) {
            // 嵌套键文案：外层模板与 gzip 原因都在渲染时按当前语言求值；原始数据不查表。
            assignError(error, ErrorText::dynamicText([gzipError] {
                return i18n::translate("imports.files.servers.gzip_failed",
                                       QVariantList{gzipError.render()});
            }));
            return false;
        }
    } else {
        nbt = fileBytes;
    }
    return parseServersNbt(nbt, out, error);
}

// 把界面提交的可见服务器列表与文件里隐藏的条目合并：可见条目按地址/名称对应后沿用未知字段，隐藏条目原样保留。
QList<ServerEntry> mergeServerEntries(const ServersNbt *existing, const QList<ServerEntry> &incoming)
{
    if (!existing) return incoming;
    const int existingCount = existing->entries.size();
    const int incomingCount = incoming.size();
    QList<int> matched;
    matched.fill(-1, existingCount);
    QList<quint8> used;
    used.fill(0, incomingCount);
    const auto runPass = [&](const auto &matches) {
        for (int i = 0; i < existingCount; ++i) {
            const ServerEntry &old = existing->entries.at(i);
            if (matched.at(i) >= 0 || old.hidden) continue;
            for (int j = 0; j < incomingCount; ++j) {
                if (used.at(j) || !matches(old, incoming.at(j))) continue;
                matched[i] = j;
                used[j] = 1;
                break;
            }
        }
    };
    // 依次按地址 + 名称、地址（改名）、名称（改地址）匹配，避免新服务器误继承旧条目的附加数据。
    runPass([](const ServerEntry &old, const ServerEntry &now) {
        const QString oldIp = old.ip.trimmed();
        return !oldIp.isEmpty() && oldIp == now.ip.trimmed() && old.name.trimmed() == now.name.trimmed();
    });
    runPass([](const ServerEntry &old, const ServerEntry &now) {
        const QString oldIp = old.ip.trimmed();
        return !oldIp.isEmpty() && oldIp == now.ip.trimmed();
    });
    runPass([](const ServerEntry &old, const ServerEntry &now) {
        const QString oldName = old.name.trimmed();
        return !oldName.isEmpty() && oldName == now.name.trimmed();
    });
    QList<ServerEntry> result;
    result.reserve(existingCount + incomingCount);
    for (int i = 0; i < existingCount; ++i) {
        const ServerEntry &old = existing->entries.at(i);
        if (old.hidden) {
            result.append(old); // 隐藏条目不暴露也不丢弃
            continue;
        }
        const int j = matched.at(i);
        if (j < 0) continue; // 文件里原有、但界面列表里已经没有的可见条目：删除
        ServerEntry updated = old;
        updated.name = incoming.at(j).name;
        updated.ip = incoming.at(j).ip;
        updated.icon = incoming.at(j).icon;
        updated.acceptTextures = incoming.at(j).acceptTextures;
        result.append(updated);
    }
    for (int j = 0; j < incomingCount; ++j) {
        if (!used.at(j)) result.append(incoming.at(j));
    }
    return result;
}

} // namespace

InstanceFiles::InstanceFiles(QString instancesFile, QString instancesRoot, QObject *parent)
    : QObject(parent)
    , m_instancesFile(std::move(instancesFile))
    , m_instancesRoot(std::move(instancesRoot))
{
    // 语言热切换：按当前语言重新渲染已保存的错误并通知界面；不重跑文件操作、不改错误内容/归属/
    // 快照 token，也不读写磁盘。
    if (I18n *context = I18n::instance()) {
        connect(context, &I18n::languageChanged, this, [this] { emit errorChanged(); });
    }
}

QVariantMap InstanceFiles::errorMessage() const
{
    if (m_errorToken == 0 || m_error.isEmpty()) return {};
    return {{QStringLiteral("token"), m_errorToken}, {QStringLiteral("text"), m_error.render()}};
}

QString InstanceFiles::messageText(qint64 token) const
{
    const auto found = m_retainedMessages.constFind(token);
    return found == m_retainedMessages.constEnd() ? QString() : found->render();
}

qint64 InstanceFiles::retainMessage(const ErrorText &value)
{
    if (value.isEmpty()) return 0;
    const qint64 token = m_nextMessageToken++;
    m_retainedMessages.insert(token, value);
    while (m_retainedMessages.size() > 128) m_retainedMessages.erase(m_retainedMessages.begin());
    return token;
}

void InstanceFiles::setError(const ErrorText &text)
{
    if (text.isEmpty()) {
        if (m_error.isEmpty() && m_errorToken == 0) return;
        m_error = ErrorText();
        m_errorToken = 0;
        emit errorChanged();
        return;
    }
    // 每次失败都保留一份稳定消息快照：界面可在刷新清除当前错误前按 token 捕获，
    // 清除后仍能经 messageText(token) 按当前语言重渲染。
    m_error = text;
    m_errorToken = retainMessage(text);
    emit errorChanged();
}

bool InstanceFiles::resolveInstance(const QString &instanceId, QString *root, ErrorText *error) const
{
    if (instanceId.isEmpty()) { assignError(error, keyed("imports.files.error.instance_id_empty")); return false; }
    // 每次调用都重新读取索引：实例被删除、改名或移动后立刻以最新状态为准。
    const InstanceStore store(m_instancesFile, m_instancesRoot);
    const GameInstance instance = store.instance(instanceId);
    if (!instance.isValid() || instance.directory.isEmpty()) {
        assignError(error, keyed("imports.files.error.instance_missing"));
        return false;
    }
    const QFileInfo directoryInfo(instance.directory);
    if (directoryInfo.isSymLink() || !directoryInfo.exists() || !directoryInfo.isDir()) {
        assignError(error, keyed("imports.files.error.instance_dir_unavailable"));
        return false;
    }
    const QString canonical = directoryInfo.canonicalFilePath();
    const QString storeRoot = QFileInfo(store.instancesRoot()).canonicalFilePath();
    if (canonical.isEmpty() || storeRoot.isEmpty()) {
        assignError(error, keyed("imports.files.error.instance_dir_unavailable"));
        return false;
    }
    if (canonical != storeRoot + QLatin1Char('/') + instanceId) {
        assignError(error, keyed("imports.files.error.instance_dir_outside_root"));
        return false;
    }
    *root = canonical;
    return true;
}

bool InstanceFiles::resolveFolder(const QString &instanceId, const QString &folder, bool create, QString *root,
                                  QString *absolute, ErrorText *error) const
{
    QString base;
    if (!resolveInstance(instanceId, &base, error)) return false;
    if (!editableFolder(folder)) { assignError(error, keyed("imports.files.error.unsupported_folder")); return false; }
    QString dir;
    if (create) {
        if (!resolveTargetPath(base, folder, &dir, error)) return false;
        const QFileInfo info(dir);
        if (info.exists()) {
            if (info.isSymLink() || !info.isDir() || info.canonicalFilePath() != dir) {
                assignError(error, keyed("imports.files.error.folder_unavailable"));
                return false;
            }
        } else if (!QDir().mkpath(dir)) {
            assignError(error, keyed("imports.files.error.create_dir_failed", {folder}));
            return false;
        }
    } else {
        if (!resolveExistingPath(base, folder, &dir, error)) return false;
        const QFileInfo info(dir);
        if (info.isSymLink() || !info.isDir() || info.canonicalFilePath() != dir) {
            assignError(error, keyed("imports.files.error.folder_unavailable_named", {folder}));
            return false;
        }
    }
    *root = base;
    *absolute = dir;
    return true;
}

QVariantList InstanceFiles::entries(const QString &instanceId, const QString &folder)
{
    setError(ErrorText());
    QString base;
    ErrorText error;
    if (!resolveInstance(instanceId, &base, &error)) { setError(error); return {}; }
    if (!editableFolder(folder)) { setError(keyed("imports.files.error.unsupported_folder")); return {}; }
    const QString dirPath = base + QLatin1Char('/') + folder;
    const QFileInfo dirInfo(dirPath);
    if (!dirInfo.exists()) return {};
    if (dirInfo.isSymLink() || !dirInfo.isDir()) { setError(keyed("imports.files.error.folder_unavailable")); return {}; }
    if (dirInfo.canonicalFilePath() != dirPath) { setError(keyed("imports.files.error.folder_unavailable")); return {}; }
    const QFileInfoList infos = QDir(dirPath).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot,
                                                            QDir::Name | QDir::IgnoreCase);
    QVariantList out;
    for (const QFileInfo &info : infos) {
        if (info.isSymLink()) continue;
        const QString name = info.fileName();
        if (name.isEmpty() || name.startsWith(QLatin1Char('.'))) continue;
        if (!info.isFile() && !info.isDir()) continue;
        const QString displayName = stripDisabled(name);
        if (displayName.isEmpty()) continue;
        QVariantMap item;
        item.insert(QStringLiteral("name"), name);
        item.insert(QStringLiteral("displayName"), displayName);
        item.insert(QStringLiteral("path"), folder + QLatin1Char('/') + name);
        item.insert(QStringLiteral("isDir"), info.isDir());
        item.insert(QStringLiteral("enabled"), name.endsWith(kDisabledSuffix, Qt::CaseInsensitive) == false);
        item.insert(QStringLiteral("size"), info.size());
        item.insert(QStringLiteral("modifiedMs"), info.lastModified().toMSecsSinceEpoch());
        out.append(item);
    }
    return out;
}

bool InstanceFiles::addFiles(const QString &instanceId, const QString &folder, const QVariantList &urls)
{
    setError(ErrorText());
    QString base;
    QString dir;
    ErrorText error;
    if (!resolveFolder(instanceId, folder, true, &base, &dir, &error)) { setError(error); return false; }
    if (urls.isEmpty()) { setError(keyed("imports.files.add.no_files_selected")); return false; }
    struct Pending { QString source; QString target; QString name; };
    QList<Pending> pending;
    QSet<QString> names;
    for (const QVariant &value : urls) {
        const QString source = localFromVariant(value);
        const QFileInfo info(source);
        if (source.isEmpty() || !info.exists() || !info.isFile() || info.isSymLink()) {
            setError(keyed("imports.files.add.only_local_files", {info.fileName().isEmpty() ? source : info.fileName()}));
            return false;
        }
        const QString canonical = info.canonicalFilePath();
        if (canonical.isEmpty() || canonical == base || canonical.startsWith(base + QLatin1Char('/'))) {
            setError(keyed("imports.files.add.inside_instance", {info.fileName()}));
            return false;
        }
        const QString name = info.fileName();
        if (name.isEmpty() || name == QStringLiteral(".") || name == QStringLiteral("..")
            || name.contains(QLatin1Char('/')) || name.contains(QLatin1Char('\\')) || name.contains(QChar())
            || name.startsWith(QLatin1Char('.'))) {
            setError(keyed("imports.files.add.invalid_file_name", {name}));
            return false;
        }
        if (names.contains(name)) { setError(keyed("imports.files.add.duplicate_name", {name})); return false; }
        names.insert(name);
        QString target;
        const QString relative = folder + QLatin1Char('/') + name;
        if (!resolveTargetPath(base, relative, &target, &error)) { setError(error); return false; }
        const QFileInfo targetInfo(target);
        if (targetInfo.isSymLink()) { setError(keyed("imports.files.error.symlink_denied")); return false; }
        if (targetInfo.exists() && !targetInfo.isFile()) {
            setError(keyed("imports.files.add.target_folder_exists", {name}));
            return false;
        }
        pending.append({source, target, name});
    }
    int done = 0;
    for (const Pending &item : pending) {
        if (!copyFileAtomic(item.source, item.target, &error)) {
            if (done > 0) {
                // 嵌套键文案：外层模板与内层失败原因都在渲染时按当前语言求值；文件名保持原始值。
                const ErrorText failure = error;
                setError(ErrorText::dynamicText([done, name = item.name, failure] {
                    return i18n::translate("imports.files.add.partial_failure",
                                           QVariantList{done, name, failure.render()});
                }));
            } else {
                setError(error);
            }
            return false;
        }
        ++done;
    }
    return true;
}

bool InstanceFiles::importFolder(const QString &instanceId, const QString &folder, const QString &sourcePath)
{
    setError(ErrorText());
    if (!packFolder(folder) && folder != QStringLiteral("saves")) {
        setError(keyed("imports.files.folder_import.unsupported_folder"));
        return false;
    }
    QString base;
    ErrorText error;
    if (!resolveInstance(instanceId, &base, &error)) { setError(error); return false; }
    const QString source = localFromString(sourcePath);
    const QFileInfo sourceInfo(source);
    if (source.isEmpty() || !sourceInfo.exists() || !sourceInfo.isDir() || sourceInfo.isSymLink()) {
        setError(keyed("imports.files.folder_import.select_local_folder"));
        return false;
    }
    const QString sourceCanonical = sourceInfo.canonicalFilePath();
    if (sourceCanonical.isEmpty() || sourceCanonical == base || sourceCanonical.startsWith(base + QLatin1Char('/'))) {
        setError(keyed("imports.files.folder_import.inside_instance"));
        return false;
    }
    const QString name = sourceInfo.fileName();
    if (name.isEmpty() || name == QStringLiteral(".") || name == QStringLiteral("..")
        || name.contains(QLatin1Char('/')) || name.contains(QLatin1Char('\\')) || name.contains(QChar())
        || name.startsWith(QLatin1Char('.'))) {
        setError(keyed("imports.files.folder_import.invalid_folder_name", {name}));
        return false;
    }
    // 内容校验：只接受真正的世界/资源包/光影包文件夹。
    const QFileInfo levelInfo(sourceCanonical + QStringLiteral("/level.dat"));
    const QFileInfo metaInfo(sourceCanonical + QStringLiteral("/pack.mcmeta"));
    const QFileInfo shadersInfo(sourceCanonical + QStringLiteral("/shaders"));
    if (folder == QStringLiteral("saves")) {
        if (levelInfo.isSymLink() || !levelInfo.isFile()) {
            setError(keyed("imports.files.folder_import.not_world"));
            return false;
        }
    } else if (folder == QStringLiteral("resourcepacks")) {
        if (metaInfo.isSymLink() || !metaInfo.isFile()) {
            setError(keyed("imports.files.folder_import.not_resource_pack"));
            return false;
        }
    } else if (folder == QStringLiteral("shaderpacks")) {
        if (shadersInfo.isSymLink() || !shadersInfo.isDir()) {
            setError(keyed("imports.files.folder_import.not_shader_pack"));
            return false;
        }
    }
    // saves 不在文件管理的可编辑目录里（不能启停/列表），但导入世界需要它存在且是真实目录。
    if (folder == QStringLiteral("saves")) {
        const QString savesPath = base + QStringLiteral("/saves");
        const QFileInfo savesInfo(savesPath);
        if (savesInfo.exists()) {
            if (savesInfo.isSymLink() || !savesInfo.isDir() || savesInfo.canonicalFilePath() != savesPath) {
                setError(keyed("imports.files.error.saves_unavailable"));
                return false;
            }
        } else if (!QDir().mkpath(savesPath)) {
            setError(keyed("imports.files.error.create_saves_failed"));
            return false;
        }
    } else {
        QString dir;
        if (!resolveFolder(instanceId, folder, true, &base, &dir, &error)) { setError(error); return false; }
    }
    const QString relative = folder + QLatin1Char('/') + name;
    QString target;
    if (!resolveTargetPath(base, relative, &target, &error)) { setError(error); return false; }
    const QFileInfo targetInfo(target);
    if (targetInfo.isSymLink()) { setError(keyed("imports.files.error.symlink_denied")); return false; }
    if (targetInfo.exists()) {
        setError(keyed("imports.files.folder_import.target_exists", {name}));
        return false;
    }
    if (!QDir().mkpath(target)) { setError(keyed("imports.files.folder_import.create_target_failed")); return false; }
    if (!copyTree(sourceCanonical, target, &error)) {
        QDir(target).removeRecursively();
        setError(error);
        return false;
    }
    return true;
}

bool InstanceFiles::setEnabled(const QString &instanceId, const QString &folder, const QString &path, bool enabled)
{
    setError(ErrorText());
    if (!editableFolder(folder)) { setError(keyed("imports.files.error.unsupported_folder")); return false; }
    QString base;
    ErrorText error;
    if (!resolveInstance(instanceId, &base, &error)) { setError(error); return false; }
    QString clean;
    if (!cleanRelative(path, &clean) || !clean.startsWith(folder + QLatin1Char('/'))) {
        setError(keyed("imports.files.error.invalid_path"));
        return false;
    }
    const QStringList parts = clean.split(QLatin1Char('/'));
    if (parts.size() != 2) { setError(keyed("imports.files.error.invalid_path")); return false; }
    QString absolute;
    if (!resolveExistingPath(base, clean, &absolute, &error)) { setError(error); return false; }
    const QFileInfo info(absolute);
    if (info.isSymLink() || (!info.isFile() && !info.isDir())) {
        setError(keyed("imports.files.error.entry_unavailable"));
        return false;
    }
    const QString name = info.fileName();
    const bool currentlyEnabled = !name.endsWith(kDisabledSuffix, Qt::CaseInsensitive);
    if (currentlyEnabled == enabled) return true;
    const QString baseName = stripDisabled(name);
    if (baseName.isEmpty()) { setError(keyed("imports.files.error.entry_name_invalid")); return false; }
    const QString newName = enabled ? baseName : (baseName + kDisabledSuffix);
    const QString target = base + QLatin1Char('/') + folder + QLatin1Char('/') + newName;
    const QFileInfo targetInfo(target);
    if (targetInfo.isSymLink()) { setError(keyed("imports.files.error.symlink_denied")); return false; }
    if (targetInfo.exists()) {
        // 嵌套键文案：动作键与外层模板都在渲染时按当前语言求值；文件名保持原始值。
        const bool enableAction = enabled;
        setError(ErrorText::dynamicText([enableAction, name, newName] {
            return i18n::translate("imports.files.error.toggle_conflict",
                                   QVariantList{i18n::translate(enableAction ? "imports.files.action.enable"
                                                                             : "imports.files.action.disable"),
                                                name, newName});
        }));
        return false;
    }
    if (!QDir(base + QLatin1Char('/') + folder).rename(name, newName)) {
        setError(keyed("imports.files.error.rename_failed", {name}));
        return false;
    }
    return true;
}

bool InstanceFiles::removeEntry(const QString &instanceId, const QString &path)
{
    setError(ErrorText());
    QString base;
    ErrorText error;
    if (!resolveInstance(instanceId, &base, &error)) { setError(error); return false; }
    QString clean;
    if (!cleanRelative(path, &clean) || clean.isEmpty()) { setError(keyed("imports.files.error.invalid_path")); return false; }
    const QStringList parts = clean.split(QLatin1Char('/'));
    if (parts.size() != 2 || !removableFolder(parts.at(0))) {
        setError(keyed("imports.files.error.delete_direct_child_only"));
        return false;
    }
    QString absolute;
    if (!resolveExistingPath(base, clean, &absolute, &error)) { setError(error); return false; }
    const QFileInfo info(absolute);
    if (info.isSymLink()) { setError(keyed("imports.files.error.symlink_denied")); return false; }
    if (info.isDir()) {
        QDir dir(absolute);
        if (!dir.removeRecursively()) { setError(keyed("imports.files.error.delete_folder_failed", {info.fileName()})); return false; }
    } else if (info.isFile()) {
        if (!QFile::remove(absolute)) { setError(keyed("imports.files.error.delete_file_failed", {info.fileName()})); return false; }
    } else {
        setError(keyed("imports.files.error.entry_unavailable"));
        return false;
    }
    return true;
}

QVariantList InstanceFiles::worlds(const QString &instanceId)
{
    setError(ErrorText());
    QString base;
    ErrorText error;
    if (!resolveInstance(instanceId, &base, &error)) { setError(error); return {}; }
    const QString dirPath = base + QStringLiteral("/saves");
    const QFileInfo dirInfo(dirPath);
    if (!dirInfo.exists()) return {};
    if (dirInfo.isSymLink() || !dirInfo.isDir() || dirInfo.canonicalFilePath() != dirPath) {
        setError(keyed("imports.files.error.saves_unavailable"));
        return {};
    }
    struct World { QString name; QString path; bool hasLevel = false; QString iconUrl; qint64 modifiedMs = 0; };
    QList<World> found;
    const QFileInfoList infos = QDir(dirPath).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden, QDir::Name);
    for (const QFileInfo &info : infos) {
        if (info.isSymLink()) continue;
        const QString name = info.fileName();
        if (name.isEmpty() || name.startsWith(QLatin1Char('.'))) continue;
        World world;
        world.name = name;
        world.path = QStringLiteral("saves/") + name;
        const QFileInfo level(info.absoluteFilePath() + QStringLiteral("/level.dat"));
        world.hasLevel = !level.isSymLink() && level.isFile();
        const QFileInfo icon(info.absoluteFilePath() + QStringLiteral("/icon.png"));
        if (!icon.isSymLink() && icon.isFile()) world.iconUrl = fileUrl(icon.absoluteFilePath());
        world.modifiedMs = world.hasLevel ? level.lastModified().toMSecsSinceEpoch()
                                          : info.lastModified().toMSecsSinceEpoch();
        found.append(world);
    }
    std::sort(found.begin(), found.end(), [](const World &a, const World &b) {
        if (a.modifiedMs != b.modifiedMs) return a.modifiedMs > b.modifiedMs;
        return a.name.localeAwareCompare(b.name) < 0;
    });
    QVariantList out;
    for (const World &world : found) {
        QVariantMap item;
        item.insert(QStringLiteral("name"), world.name);
        item.insert(QStringLiteral("path"), world.path);
        item.insert(QStringLiteral("hasLevel"), world.hasLevel);
        item.insert(QStringLiteral("iconUrl"), world.iconUrl);
        item.insert(QStringLiteral("modifiedMs"), world.modifiedMs);
        out.append(item);
    }
    return out;
}

QVariantList InstanceFiles::screenshots(const QString &instanceId)
{
    setError(ErrorText());
    QString base;
    ErrorText error;
    if (!resolveInstance(instanceId, &base, &error)) { setError(error); return {}; }
    const QString dirPath = base + QStringLiteral("/screenshots");
    const QFileInfo dirInfo(dirPath);
    if (!dirInfo.exists()) return {};
    if (dirInfo.isSymLink() || !dirInfo.isDir() || dirInfo.canonicalFilePath() != dirPath) {
        setError(keyed("imports.files.error.screenshots_unavailable"));
        return {};
    }
    struct Shot { QString name; QString url; qint64 size = 0; qint64 modifiedMs = 0; int width = 0; int height = 0; };
    QList<Shot> found;
    const QFileInfoList infos = QDir(dirPath).entryInfoList(QDir::Files | QDir::NoDotAndDotDot, QDir::Name | QDir::IgnoreCase);
    for (const QFileInfo &info : infos) {
        if (info.isSymLink() || !info.isFile()) continue;
        const QString name = info.fileName();
        if (name.startsWith(QLatin1Char('.'))) continue;
        const QString suffix = info.suffix().toLower();
        if (suffix != QStringLiteral("png") && suffix != QStringLiteral("jpg") && suffix != QStringLiteral("jpeg")) continue;
        Shot shot;
        shot.name = name;
        shot.url = fileUrl(info.absoluteFilePath());
        shot.size = info.size();
        shot.modifiedMs = info.lastModified().toMSecsSinceEpoch();
        QImageReader reader(info.absoluteFilePath());
        reader.setDecideFormatFromContent(true);
        const QSize size = reader.size();
        shot.width = size.width();
        shot.height = size.height();
        found.append(shot);
    }
    std::sort(found.begin(), found.end(), [](const Shot &a, const Shot &b) {
        if (a.modifiedMs != b.modifiedMs) return a.modifiedMs > b.modifiedMs;
        return a.name.localeAwareCompare(b.name) < 0;
    });
    QVariantList out;
    for (const Shot &shot : found) {
        QVariantMap item;
        item.insert(QStringLiteral("name"), shot.name);
        item.insert(QStringLiteral("path"), QStringLiteral("screenshots/") + shot.name);
        item.insert(QStringLiteral("url"), shot.url);
        item.insert(QStringLiteral("size"), shot.size);
        item.insert(QStringLiteral("modifiedMs"), shot.modifiedMs);
        item.insert(QStringLiteral("width"), shot.width);
        item.insert(QStringLiteral("height"), shot.height);
        out.append(item);
    }
    return out;
}

QVariantList InstanceFiles::logs(const QString &instanceId, const QString &group)
{
    setError(ErrorText());
    QString base;
    ErrorText error;
    if (!resolveInstance(instanceId, &base, &error)) { setError(error); return {}; }
    if (group != QStringLiteral("game") && group != QStringLiteral("other")) {
        setError(keyed("imports.files.logs.unsupported_group"));
        return {};
    }
    struct LogFile { QString name; QString label; QString path; QString kind; qint64 size = 0; qint64 modifiedMs = 0; bool compressed = false; };
    QList<LogFile> found;
    const auto listDir = [&](const QString &relative, const QString &kind) -> bool {
        const QString dirPath = base + QLatin1Char('/') + relative;
        const QFileInfo dirInfo(dirPath);
        if (!dirInfo.exists()) return true;
        if (dirInfo.isSymLink() || !dirInfo.isDir() || dirInfo.canonicalFilePath() != dirPath) {
            setError(keyed("imports.files.error.directory_unavailable_named", {relative}));
            return false;
        }
        const QFileInfoList infos = QDir(dirPath).entryInfoList(QDir::Files | QDir::NoDotAndDotDot, QDir::Name);
        for (const QFileInfo &info : infos) {
            if (info.isSymLink() || !info.isFile()) continue;
            const QString name = info.fileName();
            if (name.isEmpty() || name.startsWith(QLatin1Char('.'))) continue;
            const QString lower = name.toLower();
            const bool compressed = lower.endsWith(QStringLiteral(".gz"));
            const QString core = compressed ? lower.left(lower.size() - 3) : lower;
            const bool isLog = core.endsWith(QStringLiteral(".log")) || core.endsWith(QStringLiteral(".txt"));
            if (!isLog) continue;
            LogFile entry;
            entry.name = name;
            entry.path = relative + QLatin1Char('/') + name;
            entry.size = info.size();
            entry.modifiedMs = info.lastModified().toMSecsSinceEpoch();
            entry.compressed = compressed;
            if (kind == QStringLiteral("crash")) {
                entry.kind = QStringLiteral("crash");
                entry.label = i18n::text("imports.files.logs.label_crash") + name;
            } else if (name.startsWith(QStringLiteral("launcher-"), Qt::CaseInsensitive)) {
                entry.kind = QStringLiteral("launcher");
                entry.label = i18n::text("imports.files.logs.label_launcher") + name;
            } else if (compressed) {
                entry.kind = QStringLiteral("archive");
                entry.label = i18n::text("imports.files.logs.label_archive") + name;
            } else {
                entry.kind = QStringLiteral("game");
                entry.label = name;
            }
            found.append(entry);
        }
        return true;
    };
    if (group == QStringLiteral("game")) {
        if (!listDir(QStringLiteral("logs"), QStringLiteral("logs"))) return {};
        QList<LogFile> filtered;
        for (const LogFile &entry : found) {
            if (entry.kind == QStringLiteral("game")) filtered.append(entry);
        }
        found = filtered;
        std::sort(found.begin(), found.end(), [](const LogFile &a, const LogFile &b) {
            const auto rank = [](const LogFile &entry) {
                if (entry.name == QStringLiteral("latest.log")) return 0;
                if (entry.name == QStringLiteral("debug.log")) return 1;
                return 2;
            };
            if (rank(a) != rank(b)) return rank(a) < rank(b);
            if (a.modifiedMs != b.modifiedMs) return a.modifiedMs > b.modifiedMs;
            return a.name.localeAwareCompare(b.name) < 0;
        });
    } else {
        if (!listDir(QStringLiteral("logs"), QStringLiteral("logs"))) return {};
        QList<LogFile> fromLogs;
        for (const LogFile &entry : found) {
            if (entry.kind == QStringLiteral("launcher") || entry.kind == QStringLiteral("archive")) fromLogs.append(entry);
        }
        found = fromLogs;
        if (!listDir(QStringLiteral("crash-reports"), QStringLiteral("crash"))) return {};
        std::sort(found.begin(), found.end(), [](const LogFile &a, const LogFile &b) {
            if (a.modifiedMs != b.modifiedMs) return a.modifiedMs > b.modifiedMs;
            return a.name.localeAwareCompare(b.name) < 0;
        });
    }
    QVariantList out;
    for (const LogFile &entry : found) {
        QVariantMap item;
        item.insert(QStringLiteral("name"), entry.name);
        item.insert(QStringLiteral("label"), entry.label);
        item.insert(QStringLiteral("path"), entry.path);
        item.insert(QStringLiteral("kind"), entry.kind);
        item.insert(QStringLiteral("size"), entry.size);
        item.insert(QStringLiteral("modifiedMs"), entry.modifiedMs);
        item.insert(QStringLiteral("compressed"), entry.compressed);
        out.append(item);
    }
    return out;
}

QVariantMap InstanceFiles::readLog(const QString &instanceId, const QString &path, int maxBytes)
{
    setError(ErrorText());
    QVariantMap result;
    result.insert(QStringLiteral("ok"), false);
    result.insert(QStringLiteral("text"), QString());
    result.insert(QStringLiteral("totalBytes"), 0);
    result.insert(QStringLiteral("loadedBytes"), 0);
    result.insert(QStringLiteral("truncated"), false);
    result.insert(QStringLiteral("compressed"), false);
    const auto fail = [&](const ErrorText &message) {
        result.insert(QStringLiteral("error"), message.render());
        setError(message);
        // 同一失败原因的稳定消息快照；当前错误被清除后界面仍可按当前语言重渲染。
        result.insert(QStringLiteral("errorMessage"), errorMessage());
        return result;
    };
    QString base;
    ErrorText error;
    if (!resolveInstance(instanceId, &base, &error)) return fail(error);
    QString clean;
    if (!cleanRelative(path, &clean) || clean.isEmpty()) return fail(keyed("imports.files.logs.invalid_path"));
    const QStringList parts = clean.split(QLatin1Char('/'));
    if (parts.size() != 2 || (parts.at(0) != QStringLiteral("logs") && parts.at(0) != QStringLiteral("crash-reports")))
        return fail(keyed("imports.files.logs.read_scope_only"));
    const QString lower = clean.toLower();
    const bool compressed = lower.endsWith(QStringLiteral(".gz"));
    const bool allowedSuffix = lower.endsWith(QStringLiteral(".log")) || lower.endsWith(QStringLiteral(".txt"))
        || lower.endsWith(QStringLiteral(".log.gz")) || lower.endsWith(QStringLiteral(".txt.gz"));
    if (!allowedSuffix) return fail(keyed("imports.files.logs.read_type_only"));
    QString absolute;
    if (!resolveExistingPath(base, clean, &absolute, &error)) return fail(error);
    const QFileInfo info(absolute);
    if (info.isSymLink() || !info.isFile()) return fail(keyed("imports.files.logs.file_unavailable"));
    const qint64 limit = maxBytes <= 0
        ? kDefaultLogBytes
        : qBound<qint64>(qint64(4096), qint64(maxBytes), kMaxLogBytes);
    QByteArray raw;
    bool truncated = false;
    qint64 total = 0;
    if (compressed) {
        QByteArray compressedBytes;
        if (!readWholeFile(absolute, kMaxCompressedLogBytes, &compressedBytes, &error)) return fail(error);
        QByteArray inflated;
        if (!gzipInflate(compressedBytes, &inflated, kMaxInflatedBytes, &error)) return fail(error);
        total = inflated.size();
        if (inflated.size() > limit) {
            const int start = inflated.size() - static_cast<int>(limit);
            int cut = inflated.indexOf('\n', start);
            if (cut >= 0 && cut + 1 < inflated.size()) raw = inflated.mid(cut + 1);
            else raw = inflated.mid(start);
            truncated = true;
        } else {
            raw = inflated;
        }
    } else {
        total = info.size();
        QFile file(absolute);
        if (!file.open(QIODevice::ReadOnly)) return fail(keyed("imports.files.logs.read_failed", {file.errorString()}));
        if (total > limit) {
            if (!file.seek(total - limit)) return fail(keyed("imports.files.logs.seek_end_failed"));
            raw = file.read(limit);
            truncated = true;
            const int cut = raw.indexOf('\n');
            if (cut >= 0 && cut + 1 < raw.size()) raw = raw.mid(cut + 1);
        } else {
            raw = file.readAll();
        }
        if (file.error() != QFile::NoError) return fail(keyed("imports.files.logs.read_error", {file.errorString()}));
    }
    QString text = QString::fromUtf8(raw);
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    text.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    result.insert(QStringLiteral("ok"), true);
    result.insert(QStringLiteral("text"), text);
    result.insert(QStringLiteral("totalBytes"), total);
    result.insert(QStringLiteral("loadedBytes"), raw.size());
    result.insert(QStringLiteral("truncated"), truncated);
    result.insert(QStringLiteral("compressed"), compressed);
    return result;
}

bool InstanceFiles::exportLog(const QString &instanceId, const QString &path, const QString &targetPath)
{
    setError(ErrorText());
    QString base;
    ErrorText error;
    if (!resolveInstance(instanceId, &base, &error)) { setError(error); return false; }
    QString clean;
    if (!cleanRelative(path, &clean) || clean.isEmpty()) { setError(keyed("imports.files.logs.invalid_path")); return false; }
    const QStringList parts = clean.split(QLatin1Char('/'));
    if (parts.size() != 2 || (parts.at(0) != QStringLiteral("logs") && parts.at(0) != QStringLiteral("crash-reports"))) {
        setError(keyed("imports.files.logs.export_scope_only"));
        return false;
    }
    const QString lower = clean.toLower();
    const bool compressed = lower.endsWith(QStringLiteral(".gz"));
    const bool allowedSuffix = lower.endsWith(QStringLiteral(".log")) || lower.endsWith(QStringLiteral(".txt"))
        || lower.endsWith(QStringLiteral(".log.gz")) || lower.endsWith(QStringLiteral(".txt.gz"));
    if (!allowedSuffix) { setError(keyed("imports.files.logs.export_type_only")); return false; }
    QString absolute;
    if (!resolveExistingPath(base, clean, &absolute, &error)) { setError(error); return false; }
    const QFileInfo info(absolute);
    if (info.isSymLink() || !info.isFile()) { setError(keyed("imports.files.logs.file_unavailable")); return false; }
    const QString target = localFromString(targetPath);
    if (target.isEmpty() || !QDir::isAbsolutePath(target)) { setError(keyed("imports.files.logs.export_target_invalid")); return false; }
    const QFileInfo targetInfo(target);
    if (targetInfo.exists() && targetInfo.isDir()) { setError(keyed("imports.files.logs.export_target_is_dir")); return false; }
    if (!QFileInfo(targetInfo.absolutePath()).isDir()) { setError(keyed("imports.files.logs.export_parent_missing")); return false; }
    QByteArray data;
    if (compressed) {
        QByteArray compressedBytes;
        if (!readWholeFile(absolute, kMaxCompressedLogBytes, &compressedBytes, &error)) { setError(error); return false; }
        if (!gzipInflate(compressedBytes, &data, kMaxInflatedBytes, &error)) { setError(error); return false; }
    } else {
        if (!readWholeFile(absolute, kMaxCompressedLogBytes, &data, &error)) { setError(error); return false; }
    }
    QSaveFile output(target);
    if (!output.open(QIODevice::WriteOnly)) {
        setError(keyed("imports.files.logs.export_open_failed", {output.errorString()}));
        return false;
    }
    if (output.write(data) != data.size()) {
        output.cancelWriting();
        setError(keyed("imports.files.logs.export_write_failed", {output.errorString()}));
        return false;
    }
    if (!output.commit()) {
        setError(keyed("imports.files.logs.export_commit_failed", {output.errorString()}));
        return false;
    }
    return true;
}

QVariantMap InstanceFiles::servers(const QString &instanceId)
{
    setError(ErrorText());
    QVariantMap result;
    result.insert(QStringLiteral("ok"), false);
    result.insert(QStringLiteral("exists"), false);
    result.insert(QStringLiteral("servers"), QVariantList());
    const auto fail = [&](const ErrorText &message) {
        result.insert(QStringLiteral("error"), message.render());
        setError(message);
        // 同一失败原因的稳定消息快照；当前错误被清除后界面仍可按当前语言重渲染。
        result.insert(QStringLiteral("errorMessage"), errorMessage());
        return result;
    };
    QString base;
    ErrorText error;
    if (!resolveInstance(instanceId, &base, &error)) return fail(error);
    const QString path = base + QStringLiteral("/servers.dat");
    const QFileInfo info(path);
    if (!info.exists()) { result.insert(QStringLiteral("ok"), true); return result; }
    if (info.isSymLink() || !info.isFile()) return fail(keyed("imports.files.servers.not_regular_file"));
    ServersNbt document;
    if (!loadServersNbtFile(path, &document, &error)) return fail(error);
    QVariantList list;
    for (const ServerEntry &entry : document.entries) {
        if (entry.hidden) continue; // 隐藏项不在界面暴露，保存时按原始字节保留
        QVariantMap item;
        item.insert(QStringLiteral("name"), entry.name);
        item.insert(QStringLiteral("ip"), entry.ip);
        item.insert(QStringLiteral("icon"), entry.icon);
        item.insert(QStringLiteral("iconUrl"), validServerIcon(entry.icon)
                                                         ? QStringLiteral("data:image/png;base64,") + entry.icon
                                                         : QString());
        // 三态：-1 缺失（游戏会询问）、0 拒绝、1 允许。
        item.insert(QStringLiteral("acceptTextures"), entry.acceptTextures);
        list.append(item);
    }
    result.insert(QStringLiteral("ok"), true);
    result.insert(QStringLiteral("exists"), true);
    result.insert(QStringLiteral("servers"), list);
    return result;
}

bool InstanceFiles::saveServers(const QString &instanceId, const QVariantList &serversList)
{
    setError(ErrorText());
    QString base;
    ErrorText error;
    if (!resolveInstance(instanceId, &base, &error)) { setError(error); return false; }
    const QString path = base + QStringLiteral("/servers.dat");
    const QFileInfo info(path);
    if (info.isSymLink()) { setError(keyed("imports.files.error.symlink_denied")); return false; }
    if (info.exists() && !info.isFile()) { setError(keyed("imports.files.servers.not_regular_file")); return false; }
    // 现有文件无法解析时拒绝覆盖：避免把还能手动修复的内容直接抹掉（raw NBT 与旧 gzip 都要能解析）。
    ServersNbt existingDocument;
    const ServersNbt *existing = nullptr;
    if (info.exists()) {
        ErrorText existingError;
        if (!loadServersNbtFile(path, &existingDocument, &existingError)) {
            setError(keyed("imports.files.servers.existing_unreadable"));
            return false;
        }
        existing = &existingDocument;
    }
    QList<ServerEntry> incoming;
    for (const QVariant &value : serversList) {
        const QVariantMap item = value.toMap();
        if (item.isEmpty()) { setError(keyed("imports.files.servers.invalid_entry")); return false; }
        ServerEntry entry;
        entry.ip = item.value(QStringLiteral("ip")).toString().trimmed();
        entry.name = item.value(QStringLiteral("name")).toString().trimmed();
        entry.icon = item.value(QStringLiteral("icon")).toString().trimmed();
        entry.acceptTextures = serverAcceptTexturesFromVariant(item.value(QStringLiteral("acceptTextures")));
        if (entry.ip.isEmpty()) { setError(keyed("imports.files.servers.address_required")); return false; }
        if (entry.name.isEmpty()) entry.name = entry.ip;
        if (entry.ip.size() > kMaxServerTextLength || entry.name.size() > kMaxServerTextLength) {
            setError(keyed("imports.files.servers.text_too_long"));
            return false;
        }
        if (entry.icon.size() > kMaxServerIconBytes) { setError(keyed("imports.files.servers.icon_too_large")); return false; }
        for (const QChar character : entry.ip) {
            if (character.unicode() < 0x20 || character.unicode() == 0x7F) {
                setError(keyed("imports.files.servers.address_control_chars"));
                return false;
            }
        }
        for (const QChar character : entry.name) {
            if (character.unicode() < 0x20 && character != QLatin1Char('\t')) {
                setError(keyed("imports.files.servers.name_control_chars"));
                return false;
            }
        }
        incoming.append(entry);
    }
    // 隐藏条目按原始字节保留；可见条目沿用文件里的未知字段与 acceptedCodeOfConduct。
    const QList<ServerEntry> entries = mergeServerEntries(existing, incoming);
    const QByteArray nbt = buildServersNbt(existing, entries);
    QSaveFile output(path);
    if (!output.open(QIODevice::WriteOnly)) {
        setError(keyed("imports.files.servers.open_failed", {output.errorString()}));
        return false;
    }
    if (output.write(nbt) != nbt.size()) {
        output.cancelWriting();
        setError(keyed("imports.files.servers.write_failed", {output.errorString()}));
        return false;
    }
    if (!output.commit()) {
        setError(keyed("imports.files.servers.commit_failed", {output.errorString()}));
        return false;
    }
    return true;
}

bool InstanceFiles::openFolder(const QString &instanceId, const QString &path)
{
    setError(ErrorText());
    QString base;
    ErrorText error;
    if (!resolveInstance(instanceId, &base, &error)) { setError(error); return false; }
    QString absolute;
    if (!resolveExistingPath(base, path, &absolute, &error)) { setError(error); return false; }
    const QFileInfo info(absolute);
    if (info.isSymLink() || !info.isDir()) { setError(keyed("imports.files.error.folder_unavailable")); return false; }
    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(absolute))) {
        setError(keyed("imports.files.error.open_folder_failed"));
        return false;
    }
    return true;
}

bool InstanceFiles::openPath(const QString &instanceId, const QString &path)
{
    setError(ErrorText());
    QString base;
    ErrorText error;
    if (!resolveInstance(instanceId, &base, &error)) { setError(error); return false; }
    QString absolute;
    if (!resolveExistingPath(base, path, &absolute, &error)) { setError(error); return false; }
    const QFileInfo info(absolute);
    if (info.isSymLink() || !info.isFile()) { setError(keyed("imports.files.error.file_unavailable")); return false; }
    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(absolute))) {
        setError(keyed("imports.files.error.open_file_failed"));
        return false;
    }
    return true;
}

bool InstanceFiles::openVersionFolder(const QString &instanceId)
{
    setError(ErrorText());
    QString base;
    ErrorText error;
    if (!resolveInstance(instanceId, &base, &error)) { setError(error); return false; }
    const InstanceStore store(m_instancesFile, m_instancesRoot);
    const GameInstance instance = store.instance(instanceId);
    if (!instance.isValid() || instance.versionDirectory.isEmpty()) {
        setError(keyed("imports.files.error.instance_version_dir_unset"));
        return false;
    }
    const QFileInfo info(instance.versionDirectory);
    if (!info.exists() || !info.isDir()) { setError(keyed("imports.files.error.version_dir_missing")); return false; }
    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(info.canonicalFilePath()))) {
        setError(keyed("imports.files.error.open_folder_failed"));
        return false;
    }
    return true;
}

QString InstanceFiles::localPath(const QUrl &url) const
{
    return url.isLocalFile() ? url.toLocalFile() : QString();
}

bool InstanceFiles::copyText(const QString &text)
{
    setError(ErrorText());
    if (!qobject_cast<QGuiApplication *>(QCoreApplication::instance())) {
        setError(keyed("imports.files.error.clipboard_unavailable"));
        return false;
    }
    QClipboard *clipboard = QGuiApplication::clipboard();
    if (!clipboard) { setError(keyed("imports.files.error.clipboard_unavailable")); return false; }
    clipboard->setText(text);
    return true;
}

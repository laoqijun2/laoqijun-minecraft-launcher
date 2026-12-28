#pragma once

#include "packtypes.h"

#include <QByteArray>
#include <QHash>
#include <QUrl>
#include <functional>

// 整合包网络层的接缝与纯函数。真实启动器使用默认传输（QNetworkAccessManager，
// 遵守启动器代理设置）；自动化测试注入自己的 Transport，不联网。
//
// 行为约定（fetchPack / materialize / identify 共用）：
// - 所有网络地址必须是公网 HTTPS：带凭据的地址、本机/内网/链路本地字面 IP 与明显内部
//   主机名一律拒绝，重定向逐跳复核。域名解析到内网地址（DNS 重绑定）不在本层防御范围。
// - CurseForge API Key 只取自 Context::curseKey，只发送给 https://api.curseforge.com；
//   跳转到其他主机时剥离，带正文的请求遇到重定向不重发；错误信息与返回值不含 Key。
// - 大小上限：整合包 2 GiB、单个模组/附件 1 GiB、元数据 8 MiB；声明的大小同时作为该文件
//   的下载上限，声明与来源不一致时拒绝。
// - materialize 的来源顺序：记录的平台（Modrinth 版本 ID / CurseForge 文件 ID）、FTB 直链
//   与 CF ID → 清单直链 → 备用来源。已知哈希的 Modrinth 清单直链优先直接下载并按哈希校验，
//   不先请求 Modrinth API（API 仅在直链失败时作为回退）。备用来源只在 Context::policy 允许
//   自动换源时尝试；锁定下载源时跳过并提示，需改为自动或手动选择文件。
// - 下载源锁定与 moddeps.cpp 一致：Modrinth、CurseForge、FTB 与清单直链都属于官方侧外部
//   来源。锁定「仅 BMCLAPI」时，materialize 不发起任何自动外部下载、identify 不访问外部
//   API，并提示改用自动或仅官方源、手动本地补件或手填来源 ID；用户手动选择的本地文件与
//   fetchPack 的整包 HTTPS 直链始终允许。锁定「仅官方源」时主平台与清单直链仍可用，只跳过
//   备用来源。
// - resolveModrinth 必须核对返回的 project_id 与主/备用来源声明的 projectId 一致；不一致时
//   拒绝该尝试并继续下一来源，绝不改下同版本号的其他项目。
// - 文件只写入 emptyRoot 下的新路径：不覆盖已存在文件/符号链接，校验大小与已知哈希后才
//   落盘，失败或取消不留下目标文件与临时文件；path 为空时生成 mods/<安全文件名>.jar 并回填。
// - identify 先按 SHA-1 查 Modrinth，再用 Murmur2 指纹查 CurseForge（需要 Key）；两者都命中
//   时记录双来源（已有记录为 curseforge 时以 CurseForge 为主，否则 Modrinth 为主）；失败不
//   改动 File，返回可手填来源 ID 或勾选随包保存的提示。锁定「仅 BMCLAPI」时不发起识别请求。
namespace packs {
namespace net {

// 单次网络传输的硬上限：整合包 2 GiB、单个模组/附件 1 GiB、元数据响应 8 MiB。
constexpr qint64 kMaxPackBytes = 2LL * 1024 * 1024 * 1024;
constexpr qint64 kMaxItemBytes = 1LL * 1024 * 1024 * 1024;
constexpr qint64 kMaxApiBytes = 8LL * 1024 * 1024;

// 一次元数据请求。headers 只放调用方明确允许的请求头；x-api-key 由传输层按目标
// 主机再次过滤，只可能发给 CurseForge API（https://api.curseforge.com）。
struct Request {
    QByteArray method = QByteArrayLiteral("GET");
    QUrl url;
    QHash<QByteArray, QByteArray> headers;
    QByteArray body;
    qint64 maxBytes = 0; // 0 表示 kMaxApiBytes
};

struct Response {
    int status = 0; // 0 表示未取得 HTTP 响应（error 说明网络层原因）
    QByteArray body;
};

// 字节进度：已接收 / 内容总长（未知为 -1）。
using ByteProgress = std::function<void(qint64 received, qint64 total)>;

// 网络传输接缝。真实实现只接受公网 HTTPS 地址，手动跟随重定向并逐跳校验，
// 使用启动器代理设置，带总超时与大小上限；取消令牌置位时尽快中止在途请求。
class Transport {
public:
    virtual ~Transport() = default;
    // 发送有上限的请求（元数据 API / 指纹查询）。收到 HTTP 状态即返回 true 并写入
    // response->status（4xx/5xx 由调用方解释）；网络失败、超时、取消、不安全地址
    // 返回 false 并写 error。
    virtual bool send(const Request &request, const DownloadCancelPtr &cancel,
                      Response *response, QString *error) = 0;
    // 下载到 partPath（调用方保证是本次新建的临时文件）：只把 2xx 正文流式写入，
    // 超过 maxBytes、非 2xx、取消或网络失败时删除 partPath 并返回 false。
    // 成功时返回实际写入字节数。不得发送任何凭据请求头。
    virtual bool download(const QUrl &url, const QString &partPath, qint64 maxBytes,
                          const DownloadCancelPtr &cancel, const ByteProgress &progress,
                          qint64 *bytesWritten, QString *error) = 0;
};

// 默认网络传输与测试接缝。setTransportForTests 只影响当前线程；传 nullptr 恢复默认。
Transport *defaultTransport();
Transport *activeTransport();
void setTransportForTests(Transport *transport);

// 只接受公网 HTTPS 地址：拒绝 http/非 https、带用户名或凭据参数的地址、本机
// （localhost/回环）、内网/链路本地/保留 IP、单段主机名与 .local/.internal 等明显内部域名。
// 仅按字面地址与主机名判断，不做 DNS 解析校验（避免额外查询与解析竞态）。
bool publicHttpsUrl(const QUrl &url);
// 重定向目标校验：起点与目标都必须是公网 HTTPS（禁止降级、禁止跳到本机/内网）。
bool allowedRedirect(const QUrl &from, const QUrl &to);
// 是否为 CurseForge API 的 https 地址（只有它才允许收到 x-api-key）。
bool curseApiHost(const QUrl &url);
// 某一跳实际发送的请求头：x-api-key 只在起点与目标都是 CurseForge API 时保留；
// authorization/cookie 等凭据头一律不转发；含换行等控制字符的值一律丢弃。
QHash<QByteArray, QByteArray> headersForHop(const QUrl &start, const QUrl &target,
                                           const QHash<QByteArray, QByteArray> &headers);

// 相对路径安全校验（与实例落盘一致）：非空、相对、正斜杠、无 . / .. 段、无盘符或
// 冒号、无控制字符与 Windows 保留字符、非设备名。
bool safeRelativePath(const QString &path);
// 把不可信的文件名/标题整理成安全的单段文件名（去掉目录成分与非法字符）。
// 无法得到可用名字时返回空。
QString safeFileName(const QString &untrusted);

// CurseForge 文件指纹：MurmurHash2（32 位，seed=1）。curseFingerprint 处理内存字节；
// curseFingerprintFile 流式读取文件并同时返回文件大小。
quint32 curseFingerprint(const QByteArray &bytes);
quint32 curseFingerprintFile(const QString &path, qint64 *size = nullptr,
                             QString *error = nullptr);

} // namespace net
} // namespace packs

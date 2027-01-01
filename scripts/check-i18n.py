#!/usr/bin/env python3
'''启动器国际化静态检查（只读，开发与 CI 用；不参与构建，不生成语言文件）。

面向项目发布的最终状态检查：
- assets/zh_CN.lang：UTF-8（允许开头 BOM 与 CRLF）；每行“点分键=显示值”，首个等号分割；
  键仅 [A-Za-z0-9_.-]；值保留空格；反斜杠转义：双反斜杠为字面反斜杠，n/t/r/s 分别为
  换行、制表、回车、空格（s 仅在末尾空格确有需要时使用）。报告格式错误、非法或未知转义、
  末尾悬空反斜杠、空值、重复键、裸控制字符，以及键命名问题（非点分、纯数字段、行号式、
  长哈希片段、连续编号兄弟键）。
- qml/**/*.qml 与 qml/**/*.js（生产 QML/JS 脚本，tests/ 不在范围内）：qsTrId(...)、
  i18n.text(...) 与 i18n.source(...) 的第一个实参（翻译键）必须是存在的字符串字面量；
  禁止 qsTr/qsTranslate 等旧入口。
- src/*.cpp、src/*.h 与 tools/launcher-cli.cpp：i18n::text(...)、i18n::source(...)、
  i18n::translate(...) 与 i18n::message(...) 的第一个实参（翻译键）必须是存在的字符串
  字面量；禁止 QObject::tr/QCoreApplication::translate/qtTrId/QT_TR_* 旧入口；
  报告字符串、字符、正则字面量中的中文，以及字符串/注释/正则之外出现的中文或全角标点
  （含转义还原后的中文）。CJK 标识符（如现有成员名）不是文案，不报告；注释与 URL
  字面量不报告；src/auth_local.h 是本机配置，整文件跳过且不读取。
  只解析第一个实参：后续实参是占位符的原始数据（玩家名、路径、外部错误文本等），
  绝不当键，也不因其中出现字符串或键名而报错。允许的键实参形态：字符串字面量（可
  相邻拼接）、顶层三目（两个分支各为字面量键）与动态透传——单个裸标识符，或可识别
  包装（QString 转 const char* 的 .toUtf8().constData()、QVariant/JSON 取值后的
  .toString()），如 src/download.cpp 与 src/packtypes.h 的 helper。动态透传只允许
  作为翻译调用自身的第一实参，且该调用不得嵌套在另一翻译调用的实参内；三目分支一律
  按字面量键校验，不接受动态分支。动态透传在汇总中计数，其调用方传入的键（分类键表
  与 errorMentions 的参数）不被本脚本静态校验，由测试覆盖。拼接、其他嵌套调用与插值
  模板一律报错：例外仅限上述包装，避免无界放行。

不检查：tests/、动态数据、作者自定义描述（来源直通）。模板字符串的插值表达式不拆开解析调用，
整体按字面量检查中文。

- assets/en_US.lang：必须覆盖 assets/zh_CN.lang 的全部键且占位符集合一致；缺键、未知键与
  占位符不一致都会报告。en_US 缺项时逐条回退内置 zh_CN。
- 构建接入：assets/i18n.qrc 必须收录 zh_CN/en_US；launcher.pro 与 tools/cli.pro 必须
  include 各自的 i18n.pri；src/main.cpp 与 tools/launcher-cli.cpp 必须调用 i18n::initialize()。
  assets/ 不得残留未接入构建的分片语言表 part-*.lang（单一来源为 assets/zh_CN.lang 与
  assets/en_US.lang）。桌面入口的 Comment 文案来自 desktop.comment（zh_CN/en_US 底包）
  与 org.laoqijun2.local-launcher.desktop.in 模板。
仅用标准库，只读，不修改任何文件；发现任一问题退出码 1。
'''
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
LANG_FILE = 'assets/zh_CN.lang'
LANG_FILE_EN = 'assets/en_US.lang'
QRC_FILE = 'assets/i18n.qrc'
DESKTOP_TEMPLATE = 'org.laoqijun2.local-launcher.desktop.in'
QML_DIR = 'qml'
CPP_DIR = 'src'
EXTRA_CPP = ('tools/launcher-cli.cpp',)
SKIP_CPP_NAMES = {'auth_local.h'}
KEY_CHARS = set('abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-')
HEX_CHARS = set('0123456789abcdefABCDEF')
DIGITS = set('0123456789')
BS = chr(92)
NL = chr(10)
TAB = chr(9)
CR = chr(13)
WS = {' ', TAB, CR, NL, chr(12), chr(11)}
# 中文硬编码判定范围：CJK 汉字（含扩展 A/兼容/扩展 B+）、CJK 标点、全角形式。
CJK_RANGES = (
    (0x3000, 0x303F),
    (0x3400, 0x4DBF),
    (0x4E00, 0x9FFF),
    (0xF900, 0xFAFF),
    (0xFF00, 0xFFEF),
    (0x20000, 0x2A6DF),
    (0x2A700, 0x2EBEF),
    (0x30000, 0x3134F),
)
# 仅汉字表意文字（不含 CJK 标点与全角形式）：用于放行 CJK 标识符。
HAN_IDEO_RANGES = (
    (0x3400, 0x4DBF),
    (0x4E00, 0x9FFF),
    (0xF900, 0xFAFF),
    (0x20000, 0x2A6DF),
    (0x2A700, 0x2EBEF),
    (0x30000, 0x3134F),
)
CATEGORY_LABELS = {
    'lang': '语言资源',
    'call': '调用/键缺失',
    'legacy': '旧翻译入口',
    'zh': '中文硬编码',
    'source': '源码读取/词法',
}
CATEGORY_ORDER = ('lang', 'call', 'legacy', 'zh', 'source')


class Report:
    def __init__(self):
        self.items = []

    def add(self, category, where, message):
        self.items.append((category, where, message))


def shorten(text, limit=72):
    s = text.replace(NL, ' ').replace(CR, ' ').replace(TAB, ' ')
    if len(s) <= limit:
        return s
    return s[:limit - 1] + '…'


def is_cjk(ch):
    code = ord(ch)
    for low, high in CJK_RANGES:
        if low <= code <= high:
            return True
    return False


def is_han_ideograph(ch):
    code = ord(ch)
    for low, high in HAN_IDEO_RANGES:
        if low <= code <= high:
            return True
    return False


def contains_cjk(text):
    return any(is_cjk(ch) for ch in text)


def looks_like_url(text):
    s = text.strip()
    if not s or any(ch.isspace() for ch in s):
        return False
    sep = s.find('://')
    if sep > 0:
        scheme = s[:sep]
        if scheme[0].isalpha() and all(ch.isalnum() or ch in '+-.' for ch in scheme):
            return True
    return s.lower().startswith(('mailto:', 'data:', 'urn:'))


def identifier_tokens(text):
    tokens = []
    current = []
    for ch in text:
        if ch in '._-':
            if current:
                tokens.append(''.join(current))
                current = []
        else:
            current.append(ch)
    if current:
        tokens.append(''.join(current))
    return tokens


def is_line_token(token):
    low = token.lower()
    for stem in ('line', 'row', 'l'):
        if low.startswith(stem):
            rest = token[len(stem):]
            if rest[:1] in ('_', '-'):
                rest = rest[1:]
            if rest and all(ch in DIGITS for ch in rest):
                return True
    return False


def hash_token_issue(token):
    if len(token) < 8 or any(ch not in HEX_CHARS for ch in token):
        return None
    has_digit = any(ch in DIGITS for ch in token)
    if len(token) >= 12 or has_digit:
        return f'哈希式片段 {token!r}'
    return None


def key_style_issues(key):
    issues = []
    segments = key.split('.')
    if len(segments) < 2:
        issues.append('应为点分域键（至少包含一个点）')
    if any(seg == '' for seg in segments):
        issues.append('点分段不能为空')
    line_reported = set()
    for seg in segments:
        if seg.isdigit():
            issues.append(f'含纯数字段 {seg!r}（疑似行号或无意义序号）')
            line_reported.add(seg)
        elif is_line_token(seg):
            issues.append(f'含行号式段 {seg!r}')
            line_reported.add(seg)
        issue = hash_token_issue(seg)
        if issue is not None and issue not in issues:
            issues.append(issue)
    seen = set()
    for token in identifier_tokens(key):
        if token in seen:
            continue
        seen.add(token)
        if token.isdigit():
            continue
        if is_line_token(token) and token not in line_reported:
            issues.append(f'含行号式片段 {token!r}')
            line_reported.add(token)
        issue = hash_token_issue(token)
        if issue is not None and issue not in issues:
            issues.append(issue)
    return issues


def numbered_sibling_issues(keys, first_line):
    groups = {}
    for key in keys:
        end = len(key)
        while end > 0 and key[end - 1] in DIGITS:
            end -= 1
        if end == len(key) or end == 0:
            continue
        stripped = key[:end].rstrip('._-')
        if not stripped or stripped[-1] in 'vV':
            continue
        if not stripped[-1].isalpha():
            continue
        groups.setdefault(stripped, []).append((int(key[end:]), key))
    issues = []
    for stripped in sorted(groups):
        items = sorted(groups[stripped])
        nums = [num for num, _ in items]
        if len(set(nums)) < 2:
            continue
        if not any(later - earlier == 1 for earlier, later in zip(nums, nums[1:])):
            continue
        names = '、'.join(repr(key) for _, key in items)
        line = min(first_line[key] for _, key in items)
        issues.append((line, f'键 {names} 为连续编号（疑似无意义序号，请改为有语义的键名）'))
    return issues


def check_lang(report):
    rel = LANG_FILE
    path = ROOT / rel
    if not path.is_file():
        report.add('lang', rel, '文件不存在（应由专人汇总生成）')
        return None
    try:
        text = path.read_bytes().decode('utf-8')
    except UnicodeDecodeError as exc:
        report.add('lang', rel, f'不是合法 UTF-8：{exc}')
        return None
    except OSError as exc:
        report.add('lang', rel, f'无法读取：{exc}')
        return None
    return parse_lang_text(text, rel, report)


def parse_lang_text(text, rel, report):
    if text.startswith(chr(0xFEFF)):
        text = text[1:]
    if chr(0xFEFF) in text:
        report.add('lang', rel, '文件中间出现 BOM（仅允许文件开头一个）')
    entries = {}
    keys = []
    first_line = {}
    for lineno, raw in enumerate(text.split(NL), 1):
        line = raw[:-1] if raw.endswith(CR) else raw
        stripped = line.strip()
        if not stripped or stripped.startswith('#'):
            continue
        eq = line.find('=')
        if eq <= 0:
            report.add('lang', f'{rel}:{lineno}', '缺少等号或键为空')
            continue
        key = line[:eq]
        bad = [ch for ch in key if ch not in KEY_CHARS]
        if bad:
            report.add('lang', f'{rel}:{lineno}', f'键含非法字符（仅允许 [A-Za-z0-9_.-]）：{shorten(key)!r}')
            continue
        raw_value = line[eq + 1:]
        controls = sorted({ch for ch in raw_value if ord(ch) < 0x20 or ord(ch) == 0x7F})
        if controls:
            shown = '、'.join('U+%04X' % ord(ch) for ch in controls)
            report.add('lang', f'{rel}:{lineno}', f'值含裸控制字符（{shown}），请改用反斜杠 n/t/r 转义')
        out = []
        bad_escapes = []
        i = 0
        while i < len(raw_value):
            ch = raw_value[i]
            if ch != BS:
                out.append(ch)
                i += 1
                continue
            if i + 1 >= len(raw_value):
                bad_escapes.append('末尾悬空反斜杠')
                break
            nxt = raw_value[i + 1]
            if nxt == BS:
                out.append(BS)
            elif nxt == 'n':
                out.append(NL)
            elif nxt == 't':
                out.append(TAB)
            elif nxt == 'r':
                out.append(CR)
            elif nxt == 's':
                out.append(' ')
            else:
                bad_escapes.append(BS + nxt)
            i += 2
        if bad_escapes:
            report.add('lang', f'{rel}:{lineno}', '非法转义：' + '、'.join(bad_escapes) + '（仅支持双反斜杠、反斜杠 n/t/r/s）')
            continue
        value = ''.join(out)
        if not value:
            report.add('lang', f'{rel}:{lineno}', f'键 {key!r} 的值为空')
            continue
        if key in entries:
            report.add('lang', f'{rel}:{lineno}', f'重复键 {key!r}（首次在第 {first_line[key]} 行）')
            continue
        entries[key] = value
        keys.append(key)
        first_line[key] = lineno
    for key in keys:
        for reason in key_style_issues(key):
            report.add('lang', f'{rel}:{first_line[key]}', f'键 {key!r} {reason}')
    for lineno, message in numbered_sibling_issues(keys, first_line):
        report.add('lang', f'{rel}:{lineno}', message)
    return entries


PLACEHOLDER_RE = re.compile(r'%L?[0-9]+')


def placeholder_set(text):
    return set(PLACEHOLDER_RE.findall(text))


def check_english_lang(report, entries):
    rel = LANG_FILE_EN
    path = ROOT / rel
    if not path.is_file():
        report.add('lang', rel, '文件不存在（en_US 底包必须覆盖全部 zh_CN 启动器自有键）')
        return {}
    try:
        text = path.read_bytes().decode('utf-8')
    except UnicodeDecodeError as exc:
        report.add('lang', rel, f'不是合法 UTF-8：{exc}')
        return {}
    except OSError as exc:
        report.add('lang', rel, f'无法读取：{exc}')
        return {}
    english = parse_lang_text(text, rel, report)
    if entries is None:
        return english
    missing = [key for key in entries if key not in english]
    extra = [key for key in english if key not in entries]
    if missing:
        sample = '、'.join(repr(key) for key in missing[:8])
        report.add('lang', rel, f'缺少 {len(missing)} 个 zh_CN 键（en_US 必须覆盖全部启动器自有键；例：{sample}）')
    if extra:
        sample = '、'.join(repr(key) for key in extra[:8])
        report.add('lang', rel, f'含 {len(extra)} 个 zh_CN 不存在的未知键（运行时忽略；例：{sample}）')
    for key in entries:
        if key not in english:
            continue
        want = placeholder_set(entries[key])
        got = placeholder_set(english[key])
        if want != got:
            report.add('lang', rel, f'键 {key!r} 的占位符与 zh_CN 不一致：zh={sorted(want)} en={sorted(got)}')
    return english


def check_lang_sources(report):
    qrc = ROOT / QRC_FILE
    if not qrc.is_file():
        report.add('lang', QRC_FILE, '文件不存在（内置语言资源未接入）')
    else:
        try:
            text = qrc.read_text(encoding='utf-8')
        except OSError as exc:
            report.add('lang', QRC_FILE, f'无法读取：{exc}')
        else:
            for name in ('zh_CN.lang', 'en_US.lang'):
                if f'>{name}<' not in text:
                    report.add('lang', QRC_FILE, f'未收录内置语言资源 {name}')
    for rel, needle in (
        ('launcher.pro', 'include(src/i18n.pri)'),
        ('tools/cli.pro', 'include(../src/i18n.pri)'),
    ):
        path = ROOT / rel
        try:
            text = path.read_text(encoding='utf-8')
        except OSError as exc:
            report.add('source', rel, f'无法读取构建文件：{exc}')
            continue
        if needle not in text:
            report.add('source', rel, f'未接入 i18n（缺少 {needle}）')
    for rel in ('src/main.cpp', 'tools/launcher-cli.cpp'):
        path = ROOT / rel
        try:
            text = path.read_text(encoding='utf-8')
        except OSError as exc:
            report.add('source', rel, f'无法读取：{exc}')
            continue
        if 'i18n::initialize()' not in text:
            report.add('source', rel, '未调用 i18n::initialize()，界面语言不会按语言包初始化')
    assets = ROOT / 'assets'
    if assets.is_dir():
        for path in sorted(assets.glob('part-*.lang')):
            report.add('lang', path.relative_to(ROOT).as_posix(),
                       '残留未接入构建的分片语言表（单一来源应为 assets/zh_CN.lang 与 assets/en_US.lang，请删除）')
    template = ROOT / DESKTOP_TEMPLATE
    if not template.is_file():
        report.add('lang', DESKTOP_TEMPLATE, '桌面入口本地化模板不存在')
    else:
        try:
            text = template.read_text(encoding='utf-8')
        except OSError as exc:
            report.add('lang', DESKTOP_TEMPLATE, f'无法读取：{exc}')
        else:
            for name in ('desktop.comment.zh_CN', 'desktop.comment.en_US'):
                if name not in text:
                    report.add('lang', DESKTOP_TEMPLATE, f'模板缺少 {name} 占位行')


def check_desktop_keys(report, entries, english):
    if entries is not None and 'desktop.comment' not in entries:
        report.add('lang', LANG_FILE, "缺少桌面入口文案键 'desktop.comment'")
    if english and 'desktop.comment' not in english:
        report.add('lang', LANG_FILE_EN, "缺少桌面入口文案键 'desktop.comment'")

DQ = chr(34)
SQ = chr(39)
BT = chr(96)
OLD_MACROS = {'QT_TR_NOOP', 'QT_TR_NOOP_UTF8', 'QT_TRANSLATE_NOOP', 'QT_TRANSLATE_NOOP_UTF8', 'QT_TRANSLATE_NOOP3', 'QT_TRID_NOOP'}
REGEX_KEYWORDS = {'return', 'typeof', 'instanceof', 'in', 'of', 'new', 'delete', 'void', 'throw', 'case', 'do', 'else', 'yield', 'await'}
# C++ 侧取稳定键的入口；只校验第一个实参（翻译键），后续实参是占位符原始数据。
CPP_KEY_CALLS = ('text', 'source', 'translate', 'message')
# QML/JS 侧取稳定键的入口（i18n 是 main 注入的上下文属性）。
QML_KEY_CALLS = ('text', 'source')
# 实参顶层允许的成员/调用链标点：用于区分裸标识符包装和其他表达式。
CHAIN_PUNCTS = ('.', '->', '::')
# 可识别的动态透传包装：QString 转 const char*，以及 QVariant/JSON 取值后转 QString。
# 只列举这两类包装，其余嵌套调用仍报错（避免无界例外）。
DYNAMIC_WRAPPERS = ('.toUtf8().constData()', '.toString()')


def _cpp_raw_prefix(text, i):
    for prefix in ('u8R' + DQ, 'uR' + DQ, 'UR' + DQ, 'LR' + DQ, 'R' + DQ):
        if text.startswith(prefix, i):
            j = i + len(prefix)
            k = j
            while k < len(text) and text[k] not in '()' and text[k] != BS and text[k] not in WS and text[k] != DQ:
                k += 1
            if k < len(text) and text[k] == '(':
                return k + 1, text[j:k]
    return None


def _cpp_quote_index(text, i):
    for prefix in ('u8' + DQ, 'u' + DQ, 'U' + DQ, 'L' + DQ, DQ):
        if text.startswith(prefix, i):
            return i + len(prefix) - 1
    for prefix in ('u8' + SQ, 'u' + SQ, 'U' + SQ, 'L' + SQ, SQ):
        if text.startswith(prefix, i):
            return i + len(prefix) - 1
    return None


def _read_cpp_quoted(text, quote_idx, quote):
    n = len(text)
    j = quote_idx + 1
    buf = bytearray()
    lines = 0
    closed = False
    while j < n:
        ch = text[j]
        if ch == quote:
            closed = True
            j += 1
            break
        if ch == NL:
            break
        if ch != BS:
            buf.extend(ch.encode('utf-8'))
            j += 1
            continue
        j += 1
        if j >= n:
            break
        esc = text[j]
        if esc == NL:
            lines += 1
            j += 1
            continue
        if esc == CR:
            j += 1
            if j < n and text[j] == NL:
                j += 1
            lines += 1
            continue
        if esc == BS:
            buf.append(92)
            j += 1
            continue
        simple = {'n': NL, 't': TAB, 'r': CR, 'a': chr(7), 'b': chr(8), 'f': chr(12), 'v': chr(11), '?': '?'}
        if esc in simple:
            buf.extend(simple[esc].encode('utf-8'))
            j += 1
            continue
        if esc == SQ or esc == DQ:
            buf.append(ord(esc))
            j += 1
            continue
        if esc in '01234567':
            k = j
            value = 0
            count = 0
            while k < n and count < 3 and text[k] in '01234567':
                value = value * 8 + int(text[k])
                k += 1
                count += 1
            buf.append(value & 0xFF)
            j = k
            continue
        if esc == 'x':
            k = j + 1
            value = 0
            count = 0
            while k < n and count < 2 and text[k] in HEX_CHARS:
                value = value * 16 + int(text[k], 16)
                k += 1
                count += 1
            if count:
                buf.append(value & 0xFF)
                j = k
            else:
                buf.extend('x'.encode('utf-8'))
                j += 1
            continue
        if esc == 'u' or esc == 'U':
            width = 4 if esc == 'u' else 8
            k = j + 1
            digits = ''
            while k < n and len(digits) < width and text[k] in HEX_CHARS:
                digits += text[k]
                k += 1
            if digits:
                code = int(digits, 16)
                if code <= 0x10FFFF and not (0xD800 <= code <= 0xDFFF):
                    buf.extend(chr(code).encode('utf-8'))
                    j = k
                    continue
            buf.extend(esc.encode('utf-8'))
            j += 1
            continue
        buf.extend(esc.encode('utf-8'))
        j += 1
    return bytes(buf).decode('utf-8', 'replace'), j, lines, closed


def lex_cpp(text):
    tokens = []
    errors = []
    n = len(text)
    i = 0
    line = 1
    while i < n:
        ch = text[i]
        if ch == NL:
            line += 1
            i += 1
            continue
        if ch in WS:
            i += 1
            continue
        if text.startswith('//', i):
            j = text.find(NL, i)
            i = n if j < 0 else j
            continue
        if text.startswith('/*', i):
            j = text.find('*/', i + 2)
            if j < 0:
                errors.append((line, '块注释未闭合'))
                line += text.count(NL, i)
                i = n
            else:
                line += text.count(NL, i, j + 2)
                i = j + 2
            continue
        if is_cjk(ch):
            start = i
            while i < n and is_cjk(text[i]):
                i += 1
            tokens.append(('code', text[start:i], line, None))
            continue
        raw_info = _cpp_raw_prefix(text, i)
        if raw_info is not None:
            content_start, delim = raw_info
            end_marker = ')' + delim + DQ
            j = text.find(end_marker, content_start)
            start_line = line
            if j < 0:
                errors.append((line, '原始字符串未闭合'))
                content = text[content_start:]
                raw = text[i:]
                j = n
            else:
                content = text[content_start:j]
                raw = text[i:j + len(end_marker)]
                j += len(end_marker)
            tokens.append(('string', content, start_line, raw))
            line += text.count(NL, i, j)
            i = j
            continue
        quote = _cpp_quote_index(text, i)
        if quote is not None:
            quote_char = text[quote]
            start_line = line
            content, j, lines, closed = _read_cpp_quoted(text, quote, quote_char)
            if not closed:
                errors.append((start_line, '字符串或字符字面量未闭合'))
            raw = text[i:j]
            tokens.append(('char' if quote_char == SQ else 'string', content, start_line, raw))
            line += lines
            i = j
            continue
        if ch in DIGITS:
            j = i + 1
            while j < n and (text[j].isalnum() or text[j] in ('_', '.', SQ)):
                j += 1
            tokens.append(('number', text[i:j], line, None))
            i = j
            continue
        if ch in '_$' or ch.isalpha():
            j = i + 1
            while j < n and (text[j] in '_$' or text[j].isalnum()):
                j += 1
            tokens.append(('ident', text[i:j], line, None))
            i = j
            continue
        if text.startswith('::', i):
            tokens.append(('punct', '::', line, None))
            i += 2
            continue
        tokens.append(('punct', ch, line, None))
        i += 1
    return tokens, errors


def _read_js_quoted(text, quote_idx, quote, template):
    n = len(text)
    j = quote_idx + 1
    out = []
    lines = 0
    closed = False
    while j < n:
        ch = text[j]
        if ch == quote:
            closed = True
            j += 1
            break
        if ch == NL:
            if not template:
                break
            out.append(NL)
            lines += 1
            j += 1
            continue
        if ch != BS:
            out.append(ch)
            j += 1
            continue
        j += 1
        if j >= n:
            break
        esc = text[j]
        if esc == NL:
            lines += 1
            j += 1
            continue
        if esc == CR:
            j += 1
            if j < n and text[j] == NL:
                j += 1
            lines += 1
            continue
        if esc == BS:
            out.append(BS)
            j += 1
            continue
        if esc == 'n':
            out.append(NL)
            j += 1
            continue
        if esc == 'r':
            out.append(CR)
            j += 1
            continue
        if esc == 't':
            out.append(TAB)
            j += 1
            continue
        if esc == 'b':
            out.append(chr(8))
            j += 1
            continue
        if esc == 'f':
            out.append(chr(12))
            j += 1
            continue
        if esc == 'v':
            out.append(chr(11))
            j += 1
            continue
        if esc == '0':
            out.append(chr(0))
            j += 1
            continue
        if esc == SQ or esc == DQ or esc == BT:
            out.append(esc)
            j += 1
            continue
        if esc == 'x':
            k = j + 1
            digits = ''
            while k < n and len(digits) < 2 and text[k] in HEX_CHARS:
                digits += text[k]
                k += 1
            if len(digits) == 2:
                out.append(chr(int(digits, 16)))
                j = k
            else:
                out.append('x')
                j += 1
            continue
        if esc == 'u':
            k = j + 1
            if k < n and text[k] == '{':
                end = text.find('}', k + 1)
                digits = text[k + 1:end] if end > k + 1 else ''
                if digits and all(c in HEX_CHARS for c in digits):
                    code = int(digits, 16)
                    if code <= 0x10FFFF and not (0xD800 <= code <= 0xDFFF):
                        out.append(chr(code))
                        j = end + 1
                        continue
                out.append('u')
                j += 1
                continue
            digits = text[k:k + 4]
            if len(digits) == 4 and all(c in HEX_CHARS for c in digits):
                code = int(digits, 16)
                if not (0xD800 <= code <= 0xDFFF):
                    out.append(chr(code))
                    j = k + 4
                    continue
            out.append('u')
            j += 1
            continue
        out.append(esc)
        j += 1
    return ''.join(out), j, lines, closed


def _scan_qml_regex(text, start):
    n = len(text)
    j = start + 1
    in_class = False
    while j < n:
        ch = text[j]
        if ch == NL:
            return None
        if ch == BS:
            if j + 1 < n and text[j + 1] == NL:
                return None
            j += 2
            continue
        if ch == '[':
            in_class = True
            j += 1
            continue
        if ch == ']':
            in_class = False
            j += 1
            continue
        if ch == '/' and not in_class:
            return j
        j += 1
    return None


def _can_start_regex(tokens):
    if not tokens:
        return True
    prev = tokens[-1]
    if prev[0] == 'punct':
        if prev[1] in (')', ']', '}'):
            return False
        if prev[1] in '+-' and len(tokens) >= 2:
            before = tokens[-2]
            if before[0] == 'punct' and before[1] == prev[1]:
                return False
        return True
    if prev[0] == 'ident':
        return prev[1] in REGEX_KEYWORDS
    return False


def lex_qml(text):
    tokens = []
    errors = []
    n = len(text)
    i = 0
    line = 1
    while i < n:
        ch = text[i]
        if ch == NL:
            line += 1
            i += 1
            continue
        if ch in WS:
            i += 1
            continue
        if text.startswith('//', i):
            j = text.find(NL, i)
            i = n if j < 0 else j
            continue
        if text.startswith('/*', i):
            j = text.find('*/', i + 2)
            if j < 0:
                errors.append((line, '块注释未闭合'))
                line += text.count(NL, i)
                i = n
            else:
                line += text.count(NL, i, j + 2)
                i = j + 2
            continue
        if is_cjk(ch):
            start = i
            while i < n and is_cjk(text[i]):
                i += 1
            tokens.append(('code', text[start:i], line, None))
            continue
        if ch == '/':
            if _can_start_regex(tokens):
                close = _scan_qml_regex(text, i)
                if close is not None:
                    tokens.append(('regex', text[i + 1:close], line, text[i:close + 1]))
                    i = close + 1
                    continue
            tokens.append(('punct', '/', line, None))
            i += 1
            continue
        if ch == SQ or ch == DQ or ch == BT:
            template = ch == BT
            start_line = line
            value, j, lines, closed = _read_js_quoted(text, i, ch, template)
            if not closed:
                errors.append((start_line, '模板字符串未闭合' if template else '字符串字面量未闭合'))
            tokens.append(('template' if template else 'string', value, start_line, text[i:j]))
            line += lines
            i = j
            continue
        if ch in DIGITS:
            j = i + 1
            while j < n and (text[j].isalnum() or text[j] in '._'):
                j += 1
            tokens.append(('number', text[i:j], line, None))
            i = j
            continue
        if ch in '_$' or ch.isalpha():
            j = i + 1
            while j < n and (text[j] in '_$' or text[j].isalnum()):
                j += 1
            tokens.append(('ident', text[i:j], line, None))
            i = j
            continue
        tokens.append(('punct', ch, line, None))
        i += 1
    return tokens, errors


def _find_close_paren(tokens, open_index):
    depth = 0
    for j in range(open_index, len(tokens)):
        kind, value, _, _ = tokens[j]
        if kind != 'punct':
            continue
        if value == '(':
            depth += 1
        elif value == ')':
            depth -= 1
            if depth == 0:
                return j
    return None


def _is_punct(tokens, index, value):
    return 0 <= index < len(tokens) and tokens[index][0] == 'punct' and tokens[index][1] == value


def _is_ident(tokens, index, value):
    return 0 <= index < len(tokens) and tokens[index][0] == 'ident' and tokens[index][1] == value


def scan_hardcoded_chinese(tokens, rel, report):
    for kind, value, line, raw in tokens:
        if kind in ('ident', 'punct', 'number'):
            continue
        if kind == 'code':
            if contains_cjk(value) and not all(is_han_ideograph(ch) for ch in value):
                report.add('zh', f'{rel}:{line}', f'字符串、注释、正则之外出现中文或全角标点：{shorten(value)}')
            continue
        if kind in ('string', 'template') and looks_like_url(value):
            continue
        if not contains_cjk(value):
            continue
        snippet = raw if raw is not None else value
        if kind == 'regex':
            message = '正则字面量含中文（硬编码；本地化后逻辑会失效）'
        elif kind == 'char':
            message = '字符字面量含中文'
        elif kind == 'template':
            message = '模板字符串含中文硬编码（应使用 qsTrId/i18n.text 或 i18n::text）'
        else:
            message = '字符串字面量含中文硬编码（应使用 qsTrId/i18n.text 或 i18n::text/i18n::message）'
        report.add('zh', f'{rel}:{line}', f'{message}：{shorten(snippet)}')


def _check_key(key, call, rel, line, report, entries):
    if not key or any(ch not in KEY_CHARS for ch in key):
        report.add('call', f'{rel}:{line}', f'{call}(...) 的翻译键格式非法（仅允许 [A-Za-z0-9_.-]）：{shorten(key)!r}')
        return
    if entries is not None and key not in entries:
        report.add('call', f'{rel}:{line}', f'{call}({key!r}) 的键在 {LANG_FILE} 中不存在')


def _split_call_args(tokens, open_index):
    '''按顶层逗号切分调用实参：括号、方括号与花括号内的逗号不算分隔。

    返回 (close_index, [(start, end), ...])；括号未闭合时返回 (None, None)。
    空实参（f()）返回空列表。
    '''
    close = _find_close_paren(tokens, open_index)
    if close is None:
        return None, None
    ranges = []
    depth = 0
    start = open_index + 1
    for j in range(open_index + 1, close):
        kind, value, _, _ = tokens[j]
        if kind != 'punct':
            continue
        if value in '([{':
            depth += 1
        elif value in ')]}':
            depth = max(0, depth - 1)
        elif value == ',' and depth == 0:
            ranges.append((start, j))
            start = j + 1
    ranges.append((start, close))
    return close, [(a, b) for a, b in ranges if b > a]


def _split_ternary(arg):
    '''定位实参顶层的三目运算符。

    返回 None（不是三目）、False（结构不完整或嵌套三目，无法静态识别）
    或 (问号下标, 冒号下标)。`??`/`?.` 运算符按普通运算符处理，不算三目。
    '''
    depth = 0
    question = None
    colon = None
    for i in range(len(arg)):
        kind, value, _, _ = arg[i]
        if kind != 'punct':
            continue
        if value in '([{':
            depth += 1
            continue
        if value in ')]}':
            depth = max(0, depth - 1)
            continue
        if depth != 0:
            continue
        if value == '?':
            nxt = arg[i + 1][1] if i + 1 < len(arg) and arg[i + 1][0] == 'punct' else ''
            if nxt in ('?', '.') or question is not None:
                return False
            question = i
        elif value == ':':
            if question is not None:
                if colon is not None:
                    return False
                colon = i
    if question is None and colon is None:
        return None
    if question is None or colon is None or colon < question:
        return False
    return (question, colon)


def _top_level_tokens(arg):
    '''收集实参顶层（括号外）的标识符、字符串、其他字面量与运算符。

    括号内的内容（例如包装里 QStringLiteral(...) 的原文、占位符实参）不参与判定，
    因此不会被当成翻译键。
    '''
    has_ident = False
    strings = []
    others = []
    ops = []
    depth = 0
    for kind, value, line, raw in arg:
        if kind == 'punct':
            if value in '([{':
                depth += 1
            elif value in ')]}':
                depth = max(0, depth - 1)
            elif depth == 0 and value not in CHAIN_PUNCTS:
                ops.append(value)
            continue
        if depth != 0:
            continue
        if kind == 'ident':
            has_ident = True
        elif kind in ('string', 'template'):
            strings.append((value, line, raw))
        else:
            others.append((kind, value, line, raw))
    return has_ident, strings, others, ops


def _check_key_part(part, lang, call, rel, line, report, entries, stats, allow_dynamic=True):
    '''校验单个键实参（整体或三目的一个分支）。

    allow_dynamic=False 时（如 qsTrId）不接受动态键：键必须能静态校验。
    '''
    has_ident, strings, others, ops = _top_level_tokens(part)
    if ops:
        report.add('call', f'{rel}:{line}', f'{call}(...) 的翻译键实参不能拼接或运算（{" ".join(ops)}）')
        return
    if others:
        report.add('call', f'{rel}:{line}', f'{call}(...) 的翻译键实参不是字符串字面量（含 {others[0][0]}）')
        return
    if has_ident:
        joined = ''.join(token[1] for token in part)
        recognized = any(joined.endswith(suffix) and len(joined) > len(suffix) for suffix in DYNAMIC_WRAPPERS)
        if allow_dynamic and (len(part) == 1 or recognized):
            stats['dynamic_calls'] += 1
        elif allow_dynamic:
            report.add('call', f'{rel}:{line}', f'{call}(...) 的翻译键实参是嵌套调用或变量表达式（无法静态校验）；请改为字符串字面量或可识别的动态透传包装')
        else:
            report.add('call', f'{rel}:{line}', f'{call}(...) 的翻译键实参必须是字符串字面量（不能拼接、插值、嵌套调用，也不能用变量动态传入）')
        return
    if not strings:
        report.add('call', f'{rel}:{line}', f'{call}(...) 的翻译键实参不是字符串字面量（无法静态校验）')
        return
    if lang == 'qml':
        for value, value_line, raw in strings:
            if raw is not None and '${' in raw:
                report.add('call', f'{rel}:{value_line}', f'{call}(...) 的翻译键不能使用插值模板（应写成字符串字面量）')
                continue
            _check_key(value, call, rel, value_line, report, entries)
        return
    merged = []
    for value, value_line, _raw in strings:
        if merged:
            merged[-1] = (merged[-1][0] + value, merged[-1][1])
        else:
            merged.append((value, value_line))
    for key, key_line in merged:
        _check_key(key, call, rel, key_line, report, entries)


def _check_key_arg(arg, lang, call, rel, line, report, entries, stats, allow_dynamic=True, nested=False):
    '''只校验第一个实参（翻译键）；后续实参是占位符原始数据，绝不查表、也不当键。

    nested=True 表示该调用嵌套在另一翻译调用的实参内：此时不接受动态透传（裸标识符
    或可识别包装），键必须能静态校验。三目分支一律按字面量键校验，不接受动态分支。
    '''
    if not arg:
        report.add('call', f'{rel}:{line}', f'{call}(...) 缺少翻译键实参')
        return
    ternary = _split_ternary(arg)
    if ternary is False:
        report.add('call', f'{rel}:{line}', f'{call}(...) 的三目实参结构无法静态识别；请写成“条件 ? 字面量键 : 字面量键”')
        return
    if ternary is None:
        _check_key_part(arg, lang, call, rel, line, report, entries, stats,
                        allow_dynamic and not nested)
        return
    question, colon = ternary
    _check_key_part(arg[question + 1:colon], lang, call, rel, line, report, entries, stats,
                    allow_dynamic=False)
    _check_key_part(arg[colon + 1:], lang, call, rel, line, report, entries, stats,
                    allow_dynamic=False)


def scan_cpp_calls(tokens, rel, report, entries, stats):
    n = len(tokens)
    nested_close = -1
    for idx in range(n):
        kind, value, line, _ = tokens[idx]
        if not (kind == 'ident' and value == 'i18n' and _is_punct(tokens, idx + 1, '::')):
            continue
        if idx + 3 >= n or tokens[idx + 2][0] != 'ident':
            continue
        func = tokens[idx + 2][1]
        if func not in CPP_KEY_CALLS or not _is_punct(tokens, idx + 3, '('):
            continue
        call = 'i18n::' + func
        stats['calls'] += 1
        close, args = _split_call_args(tokens, idx + 3)
        if close is None:
            report.add('call', f'{rel}:{line}', f'{call}(...) 的括号未闭合')
            continue
        nested = idx < nested_close
        if close > nested_close:
            nested_close = close
        if not args:
            report.add('call', f'{rel}:{line}', f'{call}(...) 缺少翻译键实参')
            continue
        start, end = args[0]
        _check_key_arg(tokens[start:end], 'cpp', call, rel, line, report, entries, stats,
                       nested=nested)


def scan_qml_calls(tokens, rel, report, entries, stats):
    n = len(tokens)
    nested_close = -1
    for idx in range(n):
        kind, value, line, _ = tokens[idx]
        if kind != 'ident':
            continue
        if value == 'i18n' and _is_punct(tokens, idx + 1, '.') and idx + 3 < n:
            # i18n.text(翻译键[, 参数]) / i18n.source(翻译键)：只校验第一个实参。
            if tokens[idx + 2][0] != 'ident' or tokens[idx + 2][1] not in QML_KEY_CALLS:
                continue
            if not _is_punct(tokens, idx + 3, '('):
                continue
            call = 'i18n.' + tokens[idx + 2][1]
            stats['calls'] += 1
            close, args = _split_call_args(tokens, idx + 3)
            if close is None:
                report.add('call', f'{rel}:{line}', f'{call}(...) 的括号未闭合')
                continue
            nested = idx < nested_close
            if close > nested_close:
                nested_close = close
            if not args:
                report.add('call', f'{rel}:{line}', f'{call}(...) 缺少翻译键实参')
                continue
            start, end = args[0]
            _check_key_arg(tokens[start:end], 'qml', call, rel, line, report, entries, stats,
                           nested=nested)
            continue
        if value == 'qsTrId':
            if not _is_punct(tokens, idx + 1, '('):
                continue
            stats['calls'] += 1
            close, args = _split_call_args(tokens, idx + 1)
            if close is None:
                report.add('call', f'{rel}:{line}', 'qsTrId(...) 的括号未闭合')
                continue
            nested = idx < nested_close
            if close > nested_close:
                nested_close = close
            if not args:
                report.add('call', f'{rel}:{line}', 'qsTrId(...) 缺少翻译键实参')
                continue
            start, end = args[0]
            _check_key_arg(tokens[start:end], 'qml', 'qsTrId', rel, line, report, entries, stats,
                           allow_dynamic=False, nested=nested)
        elif value in ('qsTr', 'qsTranslate') and _is_punct(tokens, idx + 1, '('):
            report.add('legacy', f'{rel}:{line}', f'使用 {value}(...)；QML 文案必须改用 qsTrId(翻译键) 或 i18n.text(翻译键)')
        elif value in OLD_MACROS:
            report.add('legacy', f'{rel}:{line}', f'使用旧翻译宏 {value}；请改用 qsTrId(翻译键) 或 i18n.text(翻译键)')


def scan_cpp_legacy(tokens, rel, report):
    n = len(tokens)
    for idx, token in enumerate(tokens):
        kind, value, line, _ = token
        if kind != 'ident':
            continue
        if value == 'tr' and _is_punct(tokens, idx + 1, '('):
            report.add('legacy', f'{rel}:{line}', '使用 tr(...)（如 QObject::tr）；请改用 i18n::text(翻译键)')
        elif value in ('QCoreApplication', 'QTranslator') and _is_punct(tokens, idx + 1, '::') and _is_ident(tokens, idx + 2, 'translate') and _is_punct(tokens, idx + 3, '('):
            report.add('legacy', f'{rel}:{line}', f'使用 {value}::translate(...)；请改用 i18n::text(翻译键)')
        elif value == 'qtTrId' and _is_punct(tokens, idx + 1, '('):
            report.add('legacy', f'{rel}:{line}', '使用 qtTrId(...)；请改用 i18n::text(翻译键)')
        elif value in OLD_MACROS:
            report.add('legacy', f'{rel}:{line}', f'使用旧翻译宏 {value}；请改用 i18n::text(翻译键)')


def scan_source(rel, kind, report, entries, stats):
    path = ROOT / rel
    try:
        text = path.read_text(encoding='utf-8')
    except FileNotFoundError:
        report.add('source', rel, '文件不存在')
        return
    except UnicodeDecodeError as exc:
        report.add('source', rel, f'不是合法 UTF-8：{exc}')
        return
    except OSError as exc:
        report.add('source', rel, f'无法读取：{exc}')
        return
    if kind == 'cpp':
        tokens, lex_errors = lex_cpp(text)
    else:
        tokens, lex_errors = lex_qml(text)
    for line, message in lex_errors:
        report.add('source', f'{rel}:{line}', message)
    scan_hardcoded_chinese(tokens, rel, report)
    if kind == 'cpp':
        scan_cpp_calls(tokens, rel, report, entries, stats)
        scan_cpp_legacy(tokens, rel, report)
    else:
        scan_qml_calls(tokens, rel, report, entries, stats)


def main(argv=None):
    parser = argparse.ArgumentParser(description='检查启动器国际化资源与调用（只读）')
    parser.add_argument('--max', type=int, default=100, metavar='N', help='每类问题最多列出的条数（默认 100）')
    args = parser.parse_args(argv)
    report = Report()
    entries = check_lang(report)
    english = check_english_lang(report, entries)
    check_lang_sources(report)
    check_desktop_keys(report, entries, english)
    stats = {'lang_keys': len(entries) if entries is not None else 0, 'en_keys': len(english), 'qml_files': 0, 'js_files': 0, 'cpp_files': 0, 'calls': 0, 'dynamic_calls': 0}
    qml_dir = ROOT / QML_DIR
    if qml_dir.is_dir():
        for path in sorted(qml_dir.rglob('*.qml')):
            rel = path.relative_to(ROOT).as_posix()
            stats['qml_files'] += 1
            scan_source(rel, 'qml', report, entries, stats)
        # 生产 JS 脚本（.pragma library 等）：同一套 QML 词法与文案规则，避免绕过门禁。
        for path in sorted(qml_dir.rglob('*.js')):
            rel = path.relative_to(ROOT).as_posix()
            stats['js_files'] += 1
            scan_source(rel, 'qml', report, entries, stats)
    else:
        report.add('source', QML_DIR, '目录不存在')
    cpp_paths = []
    src_dir = ROOT / CPP_DIR
    if src_dir.is_dir():
        cpp_paths.extend(sorted(src_dir.glob('*.cpp')))
        cpp_paths.extend(sorted(src_dir.glob('*.h')))
    else:
        report.add('source', CPP_DIR, '目录不存在')
    for rel in EXTRA_CPP:
        path = ROOT / rel
        if path.is_file():
            cpp_paths.append(path)
        else:
            report.add('source', rel, '必需检查的文件不存在')
    seen = set()
    for path in cpp_paths:
        if path.name in SKIP_CPP_NAMES or path in seen:
            continue
        seen.add(path)
        rel = path.relative_to(ROOT).as_posix()
        stats['cpp_files'] += 1
        scan_source(rel, 'cpp', report, entries, stats)
    items = report.items
    if not items:
        print('i18n 检查通过：' + LANG_FILE + ' 共 ' + str(stats['lang_keys']) + ' 个键；' + LANG_FILE_EN + ' 共 ' + str(stats['en_keys']) + ' 个键；QML ' + str(stats['qml_files']) + ' 个文件；JS ' + str(stats['js_files']) + ' 个文件；C++ ' + str(stats['cpp_files']) + ' 个文件；翻译调用 ' + str(stats['calls']) + ' 处；动态键透传 ' + str(stats['dynamic_calls']) + ' 处（未静态校验）。')
        return 0
    groups = {key: [] for key in CATEGORY_ORDER}
    for category, where, message in items:
        groups[category].append((where, message))
    print(f'i18n 检查失败：共 {len(items)} 个问题。')
    limit = max(0, args.max)
    for category in CATEGORY_ORDER:
        rows = groups[category]
        if not rows:
            continue
        print()
        print('[' + CATEGORY_LABELS[category] + '] ' + str(len(rows)) + ' 个')
        for where, message in rows[:limit]:
            print('  ' + where + ': ' + message)
        if len(rows) > limit:
            print('  ... 另有 ' + str(len(rows) - limit) + ' 个同类问题未列出（--max 调整）')
    print()
    print('汇总：' + '；'.join(CATEGORY_LABELS[key] + ' ' + str(len(groups[key])) for key in CATEGORY_ORDER) + '。')
    if stats['dynamic_calls']:
        print('动态键透传 ' + str(stats['dynamic_calls']) + ' 处未静态校验（裸标识符或可识别包装）。')
    return 1


if __name__ == '__main__':
    sys.exit(main())

.pragma library

// 一次性替换 %1、%2… 占位符：替换值不会被再次扫描，
// 玩家名称、路径、文件名或版本号里的 %1/%2 会原样保留。
function formatArgs(template, values) {
    return template.replace(/%(\d+)/g, function(match, number) {
        var index = parseInt(number, 10) - 1
        return index >= 0 && index < values.length ? String(values[index]) : match
    })
}

#!/bin/sh
# 只报告项目自己的微软应用接入配置是否已在当前环境提供；不读取、不打印、不询问任何值。
# 退出码不表示资格就绪：环境变量存在也不等于应用已登记在 Minecraft 应用白名单，
# 更不等于账号持有人已授权测试账号。正式联测前需由账号持有人确认这两项。
set -eu

report() {
    name=$1
    value=$(printenv "$name" 2>/dev/null || true)
    if [ -n "$value" ]; then
        echo "$name=provided"
    else
        echo "$name=absent"
    fi
}

echo "project_microsoft_registration_check:"
report LAUNCHER_MS_CLIENT_ID
report LAUNCHER_MS_TENANT
cat <<'TXT'
owner_authorized_test_account=unverified
note: 本脚本只输出布尔状态；不要在工单、日志或提交里粘贴变量值、令牌或任何登录凭据。
note: 缺少已登记的项目接入配置或账号持有人授权时，不进行真实微软登录联测。
TXT

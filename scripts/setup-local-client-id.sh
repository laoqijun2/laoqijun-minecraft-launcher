#!/usr/bin/env bash
# 生成本机未跟踪的 Microsoft 应用接入配置文件 src/auth_local.h。
# 该文件被 .gitignore 排除，不会随公开仓库同步；脚本本身不含 Client ID。
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
target="${root}/src/auth_local.h"
client_id="${1:-}"

if [[ -z "${client_id}" ]]; then
    echo "用法: $0 <Application-client-ID>" >&2
    exit 2
fi
if [[ ! "${client_id}" =~ ^[0-9a-fA-F-]{36}$ ]]; then
    echo "Client ID 应为 8-4-4-4-12 的 UUID 形式" >&2
    exit 2
fi

umask 077
cat > "${target}" <<EOF
#pragma once

// 本机微软应用接入配置：由 scripts/setup-local-client-id.sh 生成，不随仓库分发。
// 这是公开的应用标识（不是密钥），但仍只保留在本机构建中。
namespace local_auth {
inline constexpr const char *kMicrosoftClientId = "${client_id}";
}
EOF
echo "已生成 ${target}（已被 .gitignore 排除）"

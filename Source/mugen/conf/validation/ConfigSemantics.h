#pragma once

namespace mugen::conf
{
struct ConfigArchive;

// 校验归档保留的有限语义；失败不修改候选或当前配置。
bool validateConfigSemantics(const ConfigArchive& archive);
}  // namespace mugen::conf

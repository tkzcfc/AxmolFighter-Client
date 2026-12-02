#pragma once

#include "mugen/conf/battle/CommandDef.h"

#include <string>
#include <string_view>
#include <vector>

namespace mugen::conf
{
struct ConfigArchive;

// 指令串编译与打包校验；只在转换器（及其测试）中使用，sim 只读编译结果。
namespace command
{
// 把指令串编译成步骤。语法：方向 ↑↓←→↖↗↙↘，按键 <Attack> <Jump> <Skill>；不允许空白与其他字符，
// 必须以按键结尾，步数不超过 battle::kMaxCommandSteps。失败返回 false，error 为英文说明。
bool compile(std::string_view text, std::vector<battle::CommandStep>& steps, std::string& error);

// 由 archive.skill_leaf 生成全部 CommandDef（按叶子 id 升序）并做打包校验：语法、被动/基础动作叶子写指令、
// 同一基础职业谱系内两条指令步骤完全相同，以及短串是长串后缀且长串优先级更低（同终键时短串永远先命中）。
// 每条错误一个英文字符串追加到 errors。
void build(const ConfigArchive& archive, std::vector<battle::CommandDef>& out, std::vector<std::string>& errors);
}  // namespace command
}  // namespace mugen::conf

param(
    [string]$Paths = ''
)

$ErrorActionPreference = 'Stop'
$scriptRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$clientRoot = Split-Path -Parent $scriptRoot
$repoRoot = Split-Path -Parent $clientRoot
$serverRoot = Join-Path $repoRoot 'AxmolFighter-Server'
$sourceRoot = Join-Path $clientRoot 'Source'
$mugenRoot = Join-Path $sourceRoot 'mugen'
$simRoot = Join-Path $mugenRoot 'sim'
$renderRoot = Join-Path $mugenRoot 'render'
$uiRoot = Join-Path $sourceRoot 'ui'
$systemsHeader = Join-Path $simRoot 'Systems.h'

# English product name is held here and never printed. A hit is reported as the generic rule name.
$script:ProductNamePattern = 'heiyue|黑月|BlackMoon'
# Backslash after the drive letter so FairyGUI ui:// and file:// URLs are not flagged.
$script:DrivePathPattern = '(?<![A-Za-z0-9_])[A-Za-z]:\\'
# Lookbehind skips URL path segments such as rust-lang.org/reference/.
$script:PlanDocPattern = '(?i)((?<![A-Za-z0-9./])Reference[/\\]|mugen-rewrite|\.omo\b)'

$script:Violations = [System.Collections.Generic.List[string]]::new()

# This checker evaluates branches as the headless target compiles them.
# RUNTIME_IN_AXMOL=0 is undefined by StdC.h before the engine include branch;
# OLUA_AUTOCONF is not supplied by the standalone headless project.
$script:HeadlessDefinedMacros = @{
    RUNTIME_IN_AXMOL = $false
    OLUA_AUTOCONF = $false
}

function Add-Violation {
    param(
        [string]$File,
        [int]$Line,
        [string]$Rule
    )
    $relative = $File
    if ($File.StartsWith($clientRoot, [System.StringComparison]::OrdinalIgnoreCase)) {
        $relative = $File.Substring($clientRoot.Length).TrimStart('\', '/')
    }
    elseif ($File.StartsWith($repoRoot, [System.StringComparison]::OrdinalIgnoreCase)) {
        $relative = $File.Substring($repoRoot.Length).TrimStart('\', '/')
    }
    $script:Violations.Add("${relative}:${Line}: ${Rule}")
}

function Get-ScopeParts {
    if (-not $Paths) {
        return @()
    }
    $names = @()
    foreach ($part in ($Paths -split ',')) {
        $name = $part.Trim()
        if ($name) {
            $names += $name
        }
    }
    return ,$names
}

function Get-ScopeRoots {
    $parts = Get-ScopeParts
    if ($parts.Count -eq 0) {
        return @($sourceRoot)
    }
    $roots = @()
    foreach ($name in $parts) {
        $candidate = Join-Path $mugenRoot $name
        if (-not (Test-Path -LiteralPath $candidate)) {
            $candidate = Join-Path $sourceRoot $name
        }
        if (-not (Test-Path -LiteralPath $candidate)) {
            Write-Error "check scope not found: $name"
            exit 1
        }
        $roots += $candidate
    }
    return $roots
}

function Get-SourceFiles {
    param([string[]]$Roots)
    $files = @()
    foreach ($root in $Roots) {
        if (Test-Path -LiteralPath $root -PathType Leaf) {
            $files += Get-Item -LiteralPath $root
            continue
        }
        $files += Get-ChildItem -LiteralPath $root -Recurse -File -Include *.h, *.hpp, *.cpp, *.c, *.cc |
            Where-Object { $_.FullName -notmatch '[\\/]3rd[\\/]' }
    }
    return $files
}

function Get-ServerSourceFiles {
    $files = @()
    if (-not (Test-Path -LiteralPath $serverRoot)) {
        return ,$files
    }
    $roots = @()
    $battleSrc = Join-Path $serverRoot 'battle/src'
    $battleTests = Join-Path $serverRoot 'battle/tests'
    if (Test-Path -LiteralPath $battleSrc) { $roots += $battleSrc }
    if (Test-Path -LiteralPath $battleTests) { $roots += $battleTests }
    foreach ($root in $roots) {
        $files += Get-ChildItem -LiteralPath $root -Recurse -File -Include *.h, *.hpp, *.cpp, *.c, *.cc |
            Where-Object {
                $_.FullName -notmatch '[\\/](3rd|build|target)[\\/]' -and
                $_.FullName -notmatch '[\\/]protocol[\\/]'
            }
    }
    $gameRoot = Join-Path $serverRoot 'game'
    if (Test-Path -LiteralPath $gameRoot) {
        $files += Get-ChildItem -LiteralPath $gameRoot -Recurse -File -Include *.rs |
            Where-Object { $_.FullName -notmatch '[\\/](target|build|3rd)[\\/]' }
    }
    return ,$files
}

function Add-UniqueFiles {
    param(
        [System.Collections.Generic.List[System.IO.FileInfo]]$Files,
        [System.IO.FileInfo[]]$Extra
    )
    $seen = @{}
    foreach ($file in $Files) {
        $seen[$file.FullName] = $true
    }
    foreach ($file in $Extra) {
        if (-not $seen.ContainsKey($file.FullName)) {
            $Files.Add($file)
            $seen[$file.FullName] = $true
        }
    }
}

function Test-SimInScope {
    $parts = Get-ScopeParts
    if ($parts.Count -eq 0) {
        return $true
    }
    return ($parts -contains 'sim') -or ($parts -contains 'render') -or ($parts -contains 'ui')
}

function Strip-Comments {
    param([string]$Text)
    $normalized = $Text.Replace("`r`n", "`n").Replace("`r", "`n")
    $withoutBlock = [regex]::Replace($normalized, '(?s)/\*.*?\*/', {
            param($match)
            return (' ' * $match.Value.Length)
        })
    $lines = $withoutBlock.Split([char]10)
    for ($i = 0; $i -lt $lines.Count; $i++) {
        $lines[$i] = [regex]::Replace($lines[$i], '//.*$', '')
    }
    return ,$lines
}

function Get-ActiveLines {
    param([string[]]$Lines)
    $active = New-Object bool[] $Lines.Count
    $region = New-Object System.Collections.Generic.Stack[bool]
    $taken = New-Object System.Collections.Generic.Stack[bool]
    $region.Push($true)
    for ($i = 0; $i -lt $Lines.Count; $i++) {
        $trimmed = $Lines[$i].Trim()
        if ($trimmed -match '^#\s*endif\b') {
            if ($region.Count -gt 1) {
                [void]$region.Pop()
                [void]$taken.Pop()
            }
        }
        elseif ($trimmed -match '^#\s*(ifdef|ifndef|if)\b') {
            $parent = $region.Peek()
            $arm = $false
            if ($parent -and (Test-Directive $trimmed)) { $arm = $true }
            $region.Push($arm)
            $taken.Push($arm)
        }
        elseif ($trimmed -match '^#\s*(elif|else)\b') {
            $parentActive = $true
            if ($region.Count -gt 1) {
                [void]$region.Pop()
                $already = $taken.Pop()
                $parentActive = $region.Peek()
            }
            else {
                $already = $false
            }
            $arm = $false
            if ($parentActive -and -not $already) {
                if ($trimmed -match '^#\s*else\b') {
                    $arm = $true
                }
                else {
                    $arm = [bool](Test-Directive $trimmed)
                }
            }
            $region.Push($arm)
            $taken.Push($already -or $arm)
        }
        $active[$i] = $region.Peek()
    }
    return ,$active
}

function Test-Directive {
    param([string]$Line)
    $expr = $Line -replace '^#\s*(if|ifdef|ifndef|elif)\b', ''
    $expr = $expr.Trim()
    if ($Line -match '^#\s*ifndef\b') {
        if (Test-MacroDefined $expr) { return $false }
        return $true
    }
    if ($Line -match '^#\s*ifdef\b') {
        if (Test-MacroDefined $expr) { return $true }
        return $false
    }
    $defined = [regex]::Replace($expr, 'defined\s*\(\s*([A-Za-z_][A-Za-z0-9_]*)\s*\)', {
            param($match)
            if (Test-MacroDefined $match.Groups[1].Value) { '1' } else { '0' }
        })
    $defined = [regex]::Replace($defined, 'defined\s+([A-Za-z_][A-Za-z0-9_]*)', {
            param($match)
            if (Test-MacroDefined $match.Groups[1].Value) { '1' } else { '0' }
        })
    $defined = [regex]::Replace($defined, '\b([A-Za-z_][A-Za-z0-9_]*)\b', {
            param($match)
            $name = $match.Groups[1].Value
            if ($name -eq 'defined') { return $name }
            if (Test-MacroDefined $name) { '1' } else { '0' }
        })
    # 比较运算符必须优先于裸 > < 转换，且先于 ! 的替换，避免把 > 误作 PowerShell 重定向。
    $defined = $defined -replace '>=', '-ge' -replace '<=', '-le' -replace '!=', '-ne' -replace '==', '-eq' `
                        -replace '>', '-gt' -replace '<', '-lt'
    $defined = $defined -replace '&&', '-and' -replace '\|\|', '-or' -replace '!', '-not '
    try {
        return [bool](Invoke-Expression $defined)
    }
    catch {
        return $true
    }
}

function Test-MacroDefined {
    param([string]$Name)
    if ($script:HeadlessDefinedMacros.ContainsKey($Name)) {
        return [bool]$script:HeadlessDefinedMacros[$Name]
    }
    return $false
}

function Get-SimEntrypoints {
    $names = [System.Collections.Generic.List[string]]::new()
    if (-not (Test-Path -LiteralPath $systemsHeader)) {
        return ,$names
    }
    foreach ($line in [System.IO.File]::ReadAllLines($systemsHeader)) {
        if ($line -match '\bvoid\s+(run[A-Za-z0-9_]+)\s*\(\s*World') {
            $names.Add($Matches[1])
        }
    }
    return ,$names
}

function Test-CommentCitations {
    param(
        [System.IO.FileInfo]$File,
        [string[]]$RawLines
    )
    $full = $File.FullName.Replace('\', '/')
    for ($i = 0; $i -lt $RawLines.Count; $i++) {
        $line = $RawLines[$i]
        $lineNo = $i + 1
        if ($line -match $script:ProductNamePattern) {
            Add-Violation $File.FullName $lineNo 'product name'
        }
        if ($line -match $script:DrivePathPattern) {
            Add-Violation $File.FullName $lineNo 'drive-letter path'
        }
        if ($line -match $script:PlanDocPattern) {
            Add-Violation $File.FullName $lineNo 'plan-document path'
        }
    }
}

function Test-ForbiddenTokens {
    param(
        [System.IO.FileInfo]$File,
        [string[]]$Lines
    )
    $full = $File.FullName.Replace('\', '/')
    $inCoreOrSim = $full -match '/mugen/(core|sim)/'
    $checkDeterminismTokens = $inCoreOrSim
    for ($i = 0; $i -lt $Lines.Count; $i++) {
        $line = $Lines[$i]
        $lineNo = $i + 1
        if ($full -match '/mugen/conf/' -and $line -match '^\s*#\s*include\s*[<"](?:[^>"]*/)?sim/') {
            Add-Violation $File.FullName $lineNo 'conf include sim'
        }
        if ($checkDeterminismTokens) {
            if ($line -match '^\s*#\s*include\s*[<"][^>"]*(axmol|spine|imgui)') {
                Add-Violation $File.FullName $lineNo 'core/sim include axmol|spine|imgui'
            }
            if ($line -match '(^|[^A-Za-z0-9_])(float|double)([^A-Za-z0-9_]|$)' -and
                $line -notmatch '\btoFloatForRender\s*\(') {
                Add-Violation $File.FullName $lineNo 'core/sim float|double'
            }
            if ($line -match 'std::function') {
                Add-Violation $File.FullName $lineNo 'core/sim std::function'
            }
            if ($line -match 'unordered_map|unordered_set') {
                Add-Violation $File.FullName $lineNo 'core/sim unordered_map|unordered_set'
            }
        }
        # 旧的离线技能组与按树类型/拆分条目字段读取技能树的入口已删除，技能书只由玩家装配构建。
        if ($full -match '/mugen/sim/|/Source/ui/' -and
            $line -match '\b(offlineKit|findProfessionTree|treeType|leafBuffId|leafRubId)\b') {
            Add-Violation $File.FullName $lineNo 'removed skill-tree entry (offlineKit|findProfessionTree|treeType|leafBuffId|leafRubId)'
        }
        # 旧的事件码输入模型已删除：sim 只接收按键状态并自行解释，客户端只采样。
        if ($full -match '/mugen/sim/|/Source/ui/' -and
            $line -cmatch '\b(PlayerCommand|ControlEvent|ControlManagerCore|ControlKey)\b|\bCTR_[A-Z]|\bJOY[0-9A-Z]') {
            Add-Violation $File.FullName $lineNo 'removed event-code input (PlayerCommand|ControlEvent|ControlManagerCore|ControlKey|CTR_|JOY)'
        }
        # 已删除的结构和槽位解释入口不得回流。
        if ($full -match '/mugen/(sim|conf)/|/Source/ui/') {
            if ($line -match '\b(SkillRockConfig|skill_rock|EnumSkillSlot|EntitySkillGroup|EntitySkillChange)\b') {
                Add-Violation $File.FullName $lineNo 'removed skill structure'
            }
            if ($line -match '\b(keySlot|poolSlot|hasNamedSlot|debugCastSlot|slotLetter|cdSlotName|cdSlotEntry|cdSkillInSlot|coolingBaseSlots|BaseSlotsCrazyPlus|baseGroup)\b') {
                Add-Violation $File.FullName $lineNo 'removed string skill-entry API'
            }
        }
        # 施放查询、准备和提交各有唯一入口，旧的混合接口与布尔来源不得回流。
        if ($full -match '/mugen/|/Source/ui/' -and
            $line -match '\b(isAllowCast|getFightSkill|prepareSlotCast|commitPreparedCast|autoCast)\b') {
            Add-Violation $File.FullName $lineNo 'removed cast API or boolean cast source'
        }
        if ($line -match 'MG_LOG_[DIWE]\(' -and $line -match '[\u4e00-\u9fff]') {
            Add-Violation $File.FullName $lineNo 'log macro argument contains Chinese'
        }
        # 指令字符串只由转换器解析；模拟层只能查询编译步骤，旧搓招表不再参与规则。
        if ($full -match '/mugen/sim/' -and
            $line -match 'CommandRules\.h|\bcommand::(compile|build)\b|\bcommandPriority\b|\bleaf\.command\b') {
            Add-Violation $File.FullName $lineNo 'sim reads source command strings or legacy command table'
        }
        if ($full -match '/mugen/sim/' -and $line -match '\bkPvpForbiddenKeys\b') {
            Add-Violation $File.FullName $lineNo 'PVP restriction must use leaf configuration'
        }
        # 模拟层不解析源槽位编码表或字母槽位名；目标在转换器降为 SkillEntryKey。
        if ($full -match '/mugen/sim/') {
            if ($line -match '\bskill_slot_code\b|\bskill_judge_slot_code\b') {
                Add-Violation $File.FullName $lineNo 'sim skill_slot_code'
            }
            if ($line -match '\b(slotLetter|slot_letter|SlotLetter)\b') {
                Add-Violation $File.FullName $lineNo 'sim slot-letter'
            }
            if ($line -match '(==|!=)\s*"(A|X|Z|S0)"|"(A|X|Z|S0)"\s*(==|!=)|\.compare\s*\(\s*"(A|X|Z|S0)"') {
                Add-Violation $File.FullName $lineNo 'sim slot-letter string compare'
            }
            if ($line -match 'SkillEntryKind::Hotbar\s*,\s*\d+') {
                Add-Violation $File.FullName $lineNo 'sim hardcoded Hotbar index; use hotbarEntryKey'
            }
            if ($line -notmatch '\bkHotbarKeyCount\b' -and
                $line -match '(?i)hotbar' -and
                $line -match '(?:<|<=|>=|>|==|!=|=)\s*12\b' -and
                $line -notmatch '1u\s*<<\s*12\b') {
                Add-Violation $File.FullName $lineNo 'sim hardcoded hotbar count; use kHotbarKeyCount'
            }
        }
    }
}

function Test-SimSystemIsolation {
    param(
        [System.IO.FileInfo]$File,
        [string[]]$Lines,
        [string[]]$Entrypoints
    )
    $full = $File.FullName.Replace('\', '/')
    if ($full -notmatch '/mugen/sim/.+System\.cpp$') {
        return
    }
    $definedHere = @{}
    for ($i = 0; $i -lt $Lines.Count; $i++) {
        if ($Lines[$i] -match '\bvoid\s+(run[A-Za-z0-9_]+)\s*\(\s*World') {
            $definedHere[$Matches[1]] = $true
        }
    }
    for ($i = 0; $i -lt $Lines.Count; $i++) {
        $line = $Lines[$i]
        $lineNo = $i + 1
        if ($line -match '^\s*#\s*include\s*[<"]([^>"]+)[>"]') {
            $inc = $Matches[1].Replace('\', '/')
            $leaf = Split-Path $inc -Leaf
            if ($leaf -match '^[A-Za-z0-9_]*System\.(h|hpp|cpp)$' -and $leaf -ne 'Systems.h') {
                Add-Violation $File.FullName $lineNo 'sim system include of *System.h/*System.cpp'
            }
        }
        foreach ($name in $Entrypoints) {
            if ($definedHere.ContainsKey($name)) {
                continue
            }
            if ($line -match "(?:^|[^A-Za-z0-9_])(?:mugen::sim::)?${name}\s*\(") {
                Add-Violation $File.FullName $lineNo "sim system calls other entrypoint $name"
            }
        }
    }
}

function Test-PresentationBoundary {
    param(
        [System.IO.FileInfo]$File,
        [string[]]$Lines
    )
    $full = $File.FullName.Replace('\', '/')
    if ($full -notmatch '/mugen/render/|/Source/ui/') {
        return
    }
    for ($i = 0; $i -lt $Lines.Count; $i++) {
        $line = $Lines[$i]
        $lineNo = $i + 1
        if ($line -notmatch '^\s*#\s*include\s*"mugen/sim/([^"\\]+(?:/[^"\\]+)*)"') {
            continue
        }
        $inc = $Matches[1].Replace('\', '/')
        $allowed = ($inc -eq 'World.h') -or
                   ($inc -eq 'WorldSetup.h') -or
                   ($inc -eq 'BattleBootstrap.h') -or
                   # 装配规则只读配置（职业链、技能条目、栏位表），不触碰组件；UI 构造 PlayerSetup 时需要默认装配与校验。
                   ($inc -eq 'skill/LoadoutRules.h') -or
                   ($inc -like 'view/*') -or
                   ($inc -eq 'present/PresentationEvent.h') -or
                   ($inc -like 'input/*') -or
                   ($inc -like 'net/*') -or
                   ($inc -like 'rollback/*') -or
                   ($inc -like 'replay/*')
        if (-not $allowed) {
            Add-Violation $File.FullName $lineNo 'P-7 render/ui include of sim internals'
        }
    }
}

$roots = Get-ScopeRoots
$fileList = [System.Collections.Generic.List[System.IO.FileInfo]]::new()
foreach ($item in (Get-SourceFiles $roots)) {
    $fileList.Add($item)
}
if (Test-SimInScope) {
    if (Test-Path -LiteralPath $renderRoot) {
        Add-UniqueFiles $fileList (Get-SourceFiles @($renderRoot))
    }
    if (Test-Path -LiteralPath $uiRoot) {
        Add-UniqueFiles $fileList (Get-SourceFiles @($uiRoot))
    }
}

$entrypoints = Get-SimEntrypoints
foreach ($file in $fileList) {
    $text = [System.IO.File]::ReadAllText($file.FullName)
    $rawLines = $text.Replace("`r`n", "`n").Replace("`r", "`n").Split([char]10)
    Test-CommentCitations $file $rawLines
    $lines = Strip-Comments $text
    $active = Get-ActiveLines $lines
    $checked = for ($i = 0; $i -lt $lines.Count; $i++) {
        if ($active[$i]) { $lines[$i] } else { '' }
    }
    Test-ForbiddenTokens $file $checked
    Test-SimSystemIsolation $file $checked $entrypoints
    Test-PresentationBoundary $file $lines
}

if ((Get-ScopeParts).Count -eq 0) {
    foreach ($file in (Get-ServerSourceFiles)) {
        $text = [System.IO.File]::ReadAllText($file.FullName)
        $rawLines = $text.Replace("`r`n", "`n").Replace("`r", "`n").Split([char]10)
        Test-CommentCitations $file $rawLines
    }
}

if ($script:Violations.Count -gt 0) {
    $script:Violations | Sort-Object | ForEach-Object { Write-Output $_ }
    exit 1
}
exit 0

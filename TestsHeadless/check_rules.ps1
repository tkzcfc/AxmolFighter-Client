param(
    [string]$Paths = '',
    [string]$RepoRoot = '',
    [switch]$BoundaryFixture
)

$ErrorActionPreference = 'Stop'
$scriptRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
if ($RepoRoot) {
    $repoRoot = [System.IO.Path]::GetFullPath($RepoRoot)
    $clientRoot = Join-Path $repoRoot 'AxmolFighter-Client'
}
else {
    $clientRoot = Split-Path -Parent $scriptRoot
    $repoRoot = Split-Path -Parent $clientRoot
}
$serverRoot = Join-Path $repoRoot 'AxmolFighter-Server'
$sourceRoot = Join-Path $clientRoot 'Source'
$mugenRoot = Join-Path $sourceRoot 'mugen'
$simRoot = Join-Path $mugenRoot 'sim'
$renderRoot = Join-Path $mugenRoot 'render'
$avatarRoot = Join-Path $mugenRoot 'avatar'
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
    return ($parts -contains 'sim') -or ($parts -contains 'render') -or ($parts -contains 'ui') -or
           ($parts -contains 'avatar') -or ($parts -contains 'avatar/render')
}

. (Join-Path $scriptRoot 'RuleLexer.ps1')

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
        [string[]]$CommentLines
    )
    $full = $File.FullName.Replace('\', '/')
    for ($i = 0; $i -lt $CommentLines.Count; $i++) {
        $line = $CommentLines[$i]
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
        if ($full -match '/mugen/sim/ai/BehaviorTree\.(h|cpp)$' -and $line -cmatch '\bWorld\b') {
            Add-Violation $File.FullName $lineNo 'BehaviorTree must access simulation state through BehaviorContext'
        }
        if ($checkDeterminismTokens) {
            if ($line -match '^\s*#\s*include\s*[<"]([^>"]+)[>"]') {
                $includePath = $Matches[1].Replace('\', '/')
                # Engine directory segments and header families, not substrings in owned names.
                if ($includePath -match '(^|/)(?:(?:axmol|spine|spine-cpp|spine_3_4|imgui)/|axmol\.h$|imgui(?:_internal|_impl_[^/]+)?\.h$)') {
                    Add-Violation $File.FullName $lineNo 'core/sim include axmol|spine|imgui'
                }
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

# Only these checks mask literals. RuleLexer and the old literal-sensitive rules
# keep their original input. Offsets/newlines survive for physical-line diagnostics.
function Get-BoundarySource {
    param([string[]]$Lines)
    $text = (Get-RuleLexedSource ($Lines -join "`n")).CodeLines -join "`n"
    $masked = $text.ToCharArray()
    $rawStart = [regex]::new('\G(?:u8|u|U|L)?R"([^\s()\\]{0,16})\(')
    $i = 0
    while ($i -lt $text.Length) {
        $start = $i
        $raw = $rawStart.Match($text, $i)
        $boundary = $i -eq 0 -or $text[$i - 1] -notmatch '[A-Za-z0-9_]'
        if ($boundary -and $raw.Success) {
            $endToken = ')' + $raw.Groups[1].Value + '"'
            $end = $text.IndexOf($endToken, $i + $raw.Length, [System.StringComparison]::Ordinal)
            $i = if ($end -lt 0) { $text.Length } else { $end + $endToken.Length }
        }
        elseif ($text[$i] -eq '"' -or $text[$i] -eq "'") {
            # A digit separator is not a character literal.
            if ($text[$i] -eq "'" -and $i -gt 0 -and $i + 1 -lt $text.Length -and
                $text[$i - 1] -match '[0-9]' -and $text[$i + 1] -match '[A-Za-z0-9]') { $i++; continue }
            $quote = $text[$i]
            $i++
            while ($i -lt $text.Length) {
                if ($text[$i] -eq '\') { $i = [Math]::Min($i + 2, $text.Length) }
                else {
                    $ch = $text[$i]
                    $i++
                    if ($ch -eq $quote) { break }
                }
            }
        }
        else { $i++; continue }
        for ($j = $start; $j -lt $i; $j++) {
            if ($masked[$j] -ne "`n") { $masked[$j] = [char]32 }
        }
    }
    $original = $text.Split([char]10)
    $code = ([string]::new($masked)).Split([char]10)
    $includes = [System.Collections.Generic.List[object]]::new()
    $trustedMacroMutations = [System.Collections.Generic.List[object]]::new()
    for ($line = 0; $line -lt $code.Count; $line++) {
        # A '#' inside any multiline literal is already masked. Header operands
        # are not code. A #define body can still contain a direct named access;
        # checking that spelling does not imply expansion of macro invocations.
        if ($code[$line] -notmatch '^\s*#') { continue }
        $first = $line
        $directive = $original[$line]
        $definition = $code[$line] -match '^\s*#\s*define\b'
        if (-not $definition) { $code[$line] = '' }
        while ($directive.EndsWith('\') -and $line + 1 -lt $code.Count) {
            if ($definition) { $code[$line] = $code[$line] -replace '\\$', ' ' }
            $line++
            $directive = $directive.Substring(0, $directive.Length - 1) + $original[$line]
            if (-not $definition) { $code[$line] = '' }
        }
        if ($directive -cmatch '^\s*#\s*(define|undef)\s+FT_FREETYPE_H\b') {
            $trustedMacroMutations.Add([pscustomobject]@{ Line = $first + 1; Directive = $directive.Trim() })
        }
        if ($directive -match '^\s*#\s*(include|include_next|import)\b(.*)$') {
            $kind = $Matches[1]
            $operand = $Matches[2].Trim()
            $path = $null
            $angle = $false
            if ($kind -eq 'include' -and $operand -match '^"([^"\r\n]+)"\s*$') { $path = $Matches[1] }
            elseif ($kind -eq 'include' -and $operand -match '^<([^>\r\n]+)>\s*$') { $path = $Matches[1]; $angle = $true }
            $includes.Add([pscustomobject]@{ Line = $first + 1; Kind = $kind; Path = $path; Angle = $angle; Operand = $operand })
        }
    }
    return [pscustomobject]@{ Code = $code -join "`n"; Includes = $includes; TrustedMacroMutations = $trustedMacroMutations }
}

function Test-PublicSimFacade {
    param([string]$Relative)
    return $Relative -in @('World.h', 'WorldSetup.h', 'BattleBootstrap.h', 'skill/LoadoutRules.h',
        'present/PresentationEvent.h', 'present/ResourcePlanQuery.h', 'town/TownCommands.h', 'debug/DebugCommands.h') -or
        $Relative -match '^(view|input|net|rollback|replay)/.+\.(h|hpp)$'
}

function Get-BoundaryKey {
    param([string]$Path)
    return [System.IO.Path]::GetFullPath($Path.Replace('\', '/')).Replace('\', '/')
}

function Get-BoundaryRelative {
    param([string]$Path)
    return [System.IO.Path]::GetRelativePath($sourceRoot, $Path).Replace('\', '/')
}

function Get-BoundaryOperand {
    param([string]$Path)
    $parts = [System.Collections.Generic.List[string]]::new()
    foreach ($part in ($Path.Replace('\', '/') -split '/')) {
        if ($part -eq '.' -or $part -eq '') { continue }
        if ($part -eq '..' -and $parts.Count -gt 0 -and $parts[$parts.Count - 1] -ne '..') {
            $parts.RemoveAt($parts.Count - 1)
        }
        else { $parts.Add($part) }
    }
    return $parts -join '/'
}

# Fixtures substitute a finite in-memory source map; production never scans
# third-party trees and resolves only the including directory and these roots.
$script:BoundaryFixtureSources = $null
$script:BoundarySourceCache = @{}
$script:BoundaryDependencyRoots = @()
$script:BoundaryFreeTypeHeader = ''

function Initialize-BoundaryDependencies {
    if (-not $env:AX_ROOT) { throw 'AX_ROOT is required for include boundary checks' }
    $engineRoot = Get-BoundaryKey $env:AX_ROOT
    # These are compiler include directories, not header-name exemptions.
    foreach ($relative in @('core', 'extensions', 'extensions/fairygui/src',
        'extensions/spine/runtime/include', 'extensions/spine/src', 'extensions/ImGui/src/ImGui',
        'extensions/fairygui/src/fairygui', '3rdparty', '3rdparty/fmt/include',
        '3rdparty/freetype/include', '3rdparty/yasio')) {
        $root = Get-BoundaryKey (Join-Path $engineRoot $relative)
        if (-not (Test-Path -LiteralPath $root -PathType Container)) {
            throw "Trusted include directory does not exist: $root"
        }
        $script:BoundaryDependencyRoots += [pscustomobject]@{
            Path = $root; Engine = $relative -eq 'core' -or $relative.StartsWith('extensions')
        }
    }
    $script:BoundaryFreeTypeHeader = Get-BoundaryKey (Join-Path $engineRoot '3rdparty/freetype/include/freetype/config/ftheader.h')
    if (-not (Test-Path -LiteralPath $script:BoundaryFreeTypeHeader -PathType Leaf)) {
        throw "Trusted FreeType macro header does not exist: $script:BoundaryFreeTypeHeader"
    }
}

function Test-BoundarySymlink {
    param([string]$Path, [string]$Root)
    if ($null -ne $script:BoundaryFixtureSources) { return $false }
    $cursor = Get-Item -LiteralPath $Path
    while ($null -ne $cursor) {
        if ($cursor.LinkType) { return $true }
        if ((Get-BoundaryKey $cursor.FullName) -ceq $Root) { break }
        $cursor = if ($cursor -is [System.IO.FileInfo]) { $cursor.Directory } else { $cursor.Parent }
    }
    return $false
}

function Get-BoundaryFreeTypeOperand {
    # Only this object-like macro is supported, from the configured dependency.
    # Project #defines never grant trust and unknown include macros still fail.
    if (-not $script:BoundaryFreeTypeHeader -or -not (Test-BoundaryFile $script:BoundaryFreeTypeHeader)) { return '' }
    $root = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $script:BoundaryFreeTypeHeader))
    if (Test-BoundarySymlink $script:BoundaryFreeTypeHeader (Get-BoundaryKey $root)) { return '' }
    $lines = if ($null -ne $script:BoundaryFixtureSources) { $script:BoundaryFixtureSources[$script:BoundaryFreeTypeHeader] }
             else { [System.IO.File]::ReadAllLines($script:BoundaryFreeTypeHeader) }
    $definitions = @([regex]::Matches(((Get-RuleLexedSource ($lines -join "`n")).CodeLines -join "`n"),
        '(?m)^\s*#\s*define\s+FT_FREETYPE_H\s+<([^>\r\n]+)>\s*$'))
    if ($definitions.Count -ne 1) { return '' }
    return $definitions[0].Groups[1].Value
}

function Test-BoundaryFile {
    param([string]$Path)
    if ($null -ne $script:BoundaryFixtureSources) { return $script:BoundaryFixtureSources.ContainsKey($Path) }
    return Test-Path -LiteralPath $Path -PathType Leaf
}

function Get-BoundaryFileSource {
    param([string]$Path)
    if ($null -ne $script:BoundaryFixtureSources) { return Get-BoundarySource $script:BoundaryFixtureSources[$Path] }
    if (-not $script:BoundarySourceCache.ContainsKey($Path)) {
        $script:BoundarySourceCache[$Path] = Get-BoundarySource ([System.IO.File]::ReadAllLines($Path))
    }
    return $script:BoundarySourceCache[$Path]
}

function Resolve-BoundaryInclude {
    param([string]$From, $Include)
    $operand = $Include.Path
    if ($null -eq $operand -and $Include.Kind -eq 'include' -and $Include.Operand -ceq 'FT_FREETYPE_H') {
        $operand = Get-BoundaryFreeTypeOperand
    }
    if (-not $operand) { return [pscustomobject]@{ Problem = 'unsupported include operand'; Path = '' } }
    $operand = $operand.Replace('\', '/')
    if ($operand -match '^/|^[A-Za-z]:|[\x00-\x1f]' -or $operand -match '[:*?]') {
        return [pscustomobject]@{ Problem = 'absolute or invalid include escape'; Path = '' }
    }
    $candidates = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::Ordinal)
    $sourceKey = Get-BoundaryKey $sourceRoot
    $sourcePrefix = $sourceKey + '/'
    $searchRoots = @((Split-Path -Parent $From), $sourceRoot, $mugenRoot, (Join-Path $sourceRoot '3rd'),
        (Join-Path $sourceRoot '3rd/protobuf/src')) + @($script:BoundaryDependencyRoots | ForEach-Object { $_.Path })
    $owners = @{}
    foreach ($root in $searchRoots) {
        $candidate = Get-BoundaryKey (Join-Path $root $operand)
        $owner = $null
        if ($candidate.StartsWith($sourcePrefix, [System.StringComparison]::Ordinal)) {
            $owner = [pscustomobject]@{ Path = $sourceKey; Engine = $false; External = $false }
        }
        else {
            foreach ($dependency in $script:BoundaryDependencyRoots) {
                if ($candidate.StartsWith($dependency.Path + '/', [System.StringComparison]::Ordinal)) {
                    $owner = [pscustomobject]@{ Path = $dependency.Path; Engine = $dependency.Engine; External = $true }
                    break
                }
            }
        }
        if ($null -eq $owner) { continue }
        if (Test-BoundaryFile $candidate) {
            [void]$candidates.Add($candidate)
            $owners[$candidate] = $owner
        }
    }
    if ($candidates.Count -gt 1) { return [pscustomobject]@{ Problem = 'ambiguous include roots'; Path = '' } }
    if ($candidates.Count -eq 1) {
        $target = @($candidates)[0]
        if (Test-BoundarySymlink $target $owners[$target].Path) {
            return [pscustomobject]@{ Problem = 'symlink include escape requires review'; Path = '' }
        }
        return [pscustomobject]@{ Problem = ''; Path = $target; External = $owners[$target].External; Engine = $owners[$target].Engine }
    }
    # Standard library headers are toolchain endpoints. Every dependency edge
    # above requires a real file; vendor spellings alone grant no exemption.
    $standard = '^(algorithm|any|array|atomic|bit|bitset|cassert|cctype|cerrno|cfloat|charconv|chrono|climits|cmath|compare|concepts|condition_variable|coroutine|cstddef|cstdint|cstdio|cstdlib|cstring|ctime|deque|exception|filesystem|format|fstream|functional|future|initializer_list|iomanip|ios|iosfwd|iostream|istream|iterator|limits|list|map|memory|mutex|new|numbers|numeric|optional|ostream|queue|random|ranges|ratio|regex|semaphore|set|shared_mutex|source_location|span|sstream|stack|stdexcept|stop_token|string|string_view|system_error|thread|tuple|type_traits|typeindex|typeinfo|unordered_map|unordered_set|utility|variant|vector|version|assert\.h|stddef\.h|stdint\.h|stdio\.h|stdlib\.h|string\.h|math\.h|limits\.h|time\.h)$'
    $normalized = Get-BoundaryOperand $operand
    if ($Include.Angle -and $operand -ceq $normalized -and $normalized -match $standard) {
        return [pscustomobject]@{ Problem = ''; Path = '' }
    }
    $problem = if ($operand -match '(^|/)\.\.(/|$)') { 'unresolved include or source-root escape' }
               elseif ($Include.Angle -and $operand -notmatch '^(mugen|ui|resource|3rd)/|^\.') { 'unresolved external include requires review' }
               else { 'unresolved project include' }
    return [pscustomobject]@{ Problem = $problem; Path = '' }
}

function Test-BoundaryReachability {
    param([System.IO.FileInfo]$File, [string[]]$Lines, [ValidateSet('presentation', 'avatar', 'public')]$Policy)
    # Conservatively inspect every conditional arm. This is a finite literal
    # graph, not a preprocessor; existing headless branch checks stay separate.
    $root = Get-BoundaryKey $File.FullName
    $pending = [System.Collections.Generic.Stack[object]]::new()
    $pending.Push([pscustomobject]@{ Path = $root; Source = (Get-BoundarySource $Lines); Chain = @(); RootLine = 0; MutationOnly = $false })
    $visited = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::Ordinal)
    $mutationVisited = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::Ordinal)
    $mutationReported = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::Ordinal)
    $filesVisited = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::Ordinal)
    while ($pending.Count -gt 0) {
        $node = $pending.Pop()
        $firstVisit = if ($node.MutationOnly) { $mutationVisited.Add($node.Path) } else { $visited.Add($node.Path) }
        if (-not $firstVisit) { continue }
        [void]$filesVisited.Add($node.Path)
        if ($filesVisited.Count -gt 4096) {
            Add-Violation $root ([Math]::Max(1, $node.RootLine)) 'include reachability budget exceeded (4096 project files); review required'
            break
        }
        # Reject every project mutation, regardless of include order or branch.
        # Traversal uses a stack rather than preprocessing order, so trust must
        # never depend on whether a sibling wrapper was visited first.
        foreach ($mutation in $node.Source.TrustedMacroMutations) {
            if (-not $mutationReported.Add($node.Path + ':' + $mutation.Line)) { continue }
            $rootLine = if ($node.RootLine) { $node.RootLine } else { $mutation.Line }
            $edge = (Get-BoundaryRelative $node.Path) + ':' + $mutation.Line + ' -> ' + $mutation.Directive
            Add-Violation $root $rootLine ('project mutation of trusted include macro FT_FREETYPE_H; include chain: ' +
                ((@($node.Chain) + @($edge)) -join ' | '))
        }
        foreach ($inc in $node.Source.Includes) {
            $rootLine = if ($node.RootLine) { $node.RootLine } else { $inc.Line }
            $edge = (Get-BoundaryRelative $node.Path) + ':' + $inc.Line + ' -> ' + $inc.Operand
            $chain = @($node.Chain) + @($edge)
            $reason = ''
            $operand = if ($null -eq $inc.Path) { '' } else { Get-BoundaryOperand $inc.Path }
            $engine = $operand -match '(^|/)(?:(?:axmol|spine|spine-cpp|spine_3_4|imgui)/|axmol\.h$|imgui(?:_internal|_impl_[^/]+)?\.h$)'
            # Exactly this logging bridge edge is authorized, not adjacent
            # headers, suffix matches, wrappers, or the rest of core/.
            $bridge = $node.Path -ceq (Get-BoundaryKey (Join-Path $mugenRoot 'core/StdC.h')) -and $operand -ceq 'axmol.h'
            if (-not $node.MutationOnly -and $Policy -eq 'avatar' -and $engine -and -not $bridge) { $reason = 'avatar reaches engine header' }
            $resolved = Resolve-BoundaryInclude $node.Path $inc
            if (-not $node.MutationOnly -and -not $reason -and $Policy -eq 'avatar' -and $resolved.Engine -and -not $bridge) {
                $reason = 'avatar reaches engine header'
            }
            if (-not $reason -and $resolved.Problem) { $reason = $resolved.Problem }
            $target = $resolved.Path
            $relative = if ($target) { Get-BoundaryRelative $target } else { '' }
            if (-not $node.MutationOnly -and -not $reason -and $Policy -eq 'avatar' -and $relative -match '^(mugen/(render|avatar/render)/|ui/)') {
                $reason = 'avatar reaches presentation header'
            }
            $simRelative = if ($relative.StartsWith('mugen/sim/')) { $relative.Substring(10) } else { '' }
            if (-not $node.MutationOnly -and -not $reason -and $simRelative) {
                if ($Policy -eq 'presentation' -and -not (Test-PublicSimFacade $simRelative)) {
                    $reason = 'P-7 render/ui include of sim internals'
                }
                elseif ($Policy -eq 'public' -and $simRelative -ne 'skill/SkillEntryKey.h') {
                    $reason = 'M24 public boundary exposes sim implementation'
                }
            }
            if ($reason) {
                Add-Violation $root $rootLine ($reason + '; include chain: ' + ($chain -join ' | '))
                continue
            }
            if (-not $target -or $bridge -or $resolved.External -or $relative -match '^3rd/') { continue }
            # Facades end P-7 checking, while macro-only traversal continues
            # through owned dependencies without treating Components as an error.
            $mutationOnly = $node.MutationOnly -or ($Policy -eq 'presentation' -and $simRelative -and (Test-PublicSimFacade $simRelative))
            $pending.Push([pscustomobject]@{ Path = $target; Source = (Get-BoundaryFileSource $target); Chain = $chain; RootLine = $rootLine; MutationOnly = $mutationOnly })
        }
    }
}

function Test-PresentationBoundary {
    param([System.IO.FileInfo]$File, [string[]]$Lines)
    $full = $File.FullName.Replace('\', '/')
    if ($full -match '/mugen/(render|avatar/render)/|/Source/ui/') {
        Test-BoundaryReachability $File $Lines presentation
        $code = (Get-BoundarySource $Lines).Code
        foreach ($match in [regex]::Matches($code, '(?:\.|->)\s*(ecs|buffChain)\s*\(')) {
            $line = 1 + [regex]::Matches($code.Substring(0, $match.Index), "`n").Count
            Add-Violation $File.FullName $line ('P-7 presentation named access ' + $match.Groups[1].Value)
        }
    }
    elseif ($full -match '/mugen/avatar/' -and $full -notmatch '/mugen/avatar/render/') {
        Test-BoundaryReachability $File $Lines avatar
    }
}

function Test-PublicViewBoundary {
    param([System.IO.FileInfo]$File, [string[]]$Lines)
    $full = $File.FullName.Replace('\', '/')
    $code = (Get-BoundarySource $Lines).Code
    if ($full -match '/sim/view/[^/]+\.h$') {
        Test-BoundaryReachability $File $Lines public
        if (($code -replace '\bconst\s+(?:mugen::sim::)?World\s*&|\bWorld\s+const\s*&', '') -match '\bWorld\s*&') {
            Add-Violation $File.FullName 1 'M24 view headers must not expose mutable World'
        }
        if ($code -match '\b(debugCastEntry|spawnTownRole|spawnTownPuppet|spawnTownPortal|destroyTownEntity|setTownEntityPosition|collectRoleEffectSpineIds|collectPlayerEffectSpineIds|collectBattleEffectIds)\s*\(') {
            Add-Violation $File.FullName 1 'M24 migrated API remains in view'
        }
    }
    if ($full -match '/sim/(debug/DebugCommands|town/TownCommands|present/ResourcePlanQuery)\.h$') {
        Test-BoundaryReachability $File $Lines public
        if ($code -match '\b\w+Component\b') {
            Add-Violation $File.FullName 1 'M24 public boundary exposes sim implementation'
        }
    }
}

if ($BoundaryFixture) {
    # In-memory headers keep these fixtures independent of live source contents.
    $script:BoundaryFixtureSources = @{}
    $fixtureEngine = Get-BoundaryKey (Join-Path $repoRoot 'boundary-fixture-engine')
    foreach ($relative in @('core', 'extensions', 'extensions/fairygui/src',
        'extensions/spine/runtime/include', 'extensions/spine/src', 'extensions/ImGui/src/ImGui',
        'extensions/fairygui/src/fairygui', '3rdparty', '3rdparty/fmt/include',
        '3rdparty/freetype/include', '3rdparty/yasio')) {
        $script:BoundaryDependencyRoots += [pscustomobject]@{
            Path = (Get-BoundaryKey (Join-Path $fixtureEngine $relative))
            Engine = $relative -eq 'core' -or $relative.StartsWith('extensions')
        }
    }
    $script:BoundaryFreeTypeHeader = Get-BoundaryKey (Join-Path $fixtureEngine '3rdparty/freetype/include/freetype/config/ftheader.h')
    $script:BoundaryFixtureSources[$script:BoundaryFreeTypeHeader] = @('#define FT_FREETYPE_H <freetype/freetype.h>')
    foreach ($relative in @('core/axmol.h', 'core/axmol/base/Director.h', 'core/base/Macros.h',
        'core/2d/DrawNode.h', 'extensions/fairygui/src/fairygui/FairyGUI.h',
        'extensions/fairygui/src/fairygui/GLoader3D.h', 'extensions/fairygui/src/fairygui/display/FUISprite.h',
        'extensions/spine/runtime/include/spine/Atlas.h', 'extensions/spine/runtime/include/spine/Skeleton.h',
        'extensions/spine/src/spine/spine-axmol.h', 'extensions/ImGui/src/ImGui/imgui.h',
        'extensions/ImGui/src/ImGui/imgui_internal.h',
        '3rdparty/fmt/include/fmt/format.h', '3rdparty/freetype/include/ft2build.h',
        '3rdparty/freetype/include/freetype/freetype.h')) {
        $script:BoundaryFixtureSources[(Get-BoundaryKey (Join-Path $fixtureEngine $relative))] = @('#pragma once')
    }
    foreach ($header in @('spine/spine.h', 'spine-cpp/spine/Skeleton.h',
        'spine_3_4/SkeletonAnimation.h', 'spine_3_4/spine.h',
        'imgui_impl_axmol.h', 'imgui/imgui.h')) {
        $script:BoundaryFixtureSources[(Get-BoundaryKey (Join-Path $sourceRoot "3rd/$header"))] = @('#pragma once')
    }
    foreach ($path in @('mugen/sim/Components.h', 'mugen/sim/view/Fixture.h',
        'mugen/sim/debug/DebugCommands.h', 'mugen/sim/town/TownCommands.h',
        'mugen/sim/present/ResourcePlanQuery.h', 'mugen/sim/skill/SkillEntryKey.h',
        'mugen/sim/skill/LoadoutRules.h', 'mugen/avatar/data/SpineAssetQuery.h')) {
        $script:BoundaryFixtureSources[(Get-BoundaryKey (Join-Path $sourceRoot $path))] = @('#pragma once')
    }
    $script:BoundaryFixtureSources[(Get-BoundaryKey (Join-Path $simRoot 'World.h'))] = @('#include "Components.h"')
    $file = [System.IO.FileInfo]::new((Join-Path $simRoot 'view/Fixture.h'))
    $script:Violations.Clear()
    Test-PublicViewBoundary $file @('namespace mugen::sim::view {', 'uint64_t frame(const World& world);', '}')
    if ($script:Violations.Count -ne 0) { throw 'M24 positive view fixture failed' }
    Test-PublicViewBoundary $file @('namespace mugen::sim::view {', 'void mutate(World& world);', '}')
    if ($script:Violations.Count -eq 0) { throw 'M24 mutable World fixture was not rejected' }
    $script:Violations.Clear()
    Test-PublicViewBoundary $file @('bool debugCastEntry(World& world, Entity entity, SkillEntryKey key);')
    if ($script:Violations.Count -eq 0) { throw 'M24 stale API fixture was not rejected' }
    $file = [System.IO.FileInfo]::new((Join-Path $simRoot 'town/TownCommands.h'))
    $script:Violations.Clear()
    Test-PublicViewBoundary $file @('class World;', 'namespace town { Entity spawnTownRole(World&, int32_t, int32_t, const FixedVec3&, int32_t, std::optional<uint32_t>); }')
    if ($script:Violations.Count -ne 0) { throw 'M24 positive public command fixture failed' }
    Test-PublicViewBoundary $file @('#include "mugen/sim/Components.h"', 'struct IdentityComponent;')
    if ($script:Violations.Count -eq 0) { throw 'M24 component exposure fixture was not rejected' }
    $file = [System.IO.FileInfo]::new((Join-Path $uiRoot 'Fixture.cpp'))
    $script:Violations.Clear()
    Test-PresentationBoundary $file @('#include "mugen/sim/debug/DebugCommands.h"', '#include "mugen/sim/town/TownCommands.h"', '#include "mugen/sim/present/ResourcePlanQuery.h"')
    if ($script:Violations.Count -ne 0) { throw 'M24 P-7 allowlist positive fixture failed' }
    Test-PresentationBoundary $file @('#include "mugen/sim/Components.h"')
    if ($script:Violations.Count -eq 0) { throw 'M24 P-7 negative fixture was not rejected' }
    $engineHeaders = @(
        'axmol.h', 'axmol/base/Director.h',
        'spine/spine.h', 'spine/Skeleton.h', 'spine-cpp/spine/Skeleton.h', 'spine_3_4/SkeletonAnimation.h', 'spine_3_4/spine.h',
        'imgui.h', 'imgui_internal.h', 'imgui_impl_axmol.h', 'imgui/imgui.h'
    )
    $ownedHeaders = @(
        'mugen/avatar/data/SpineAssetQuery.h', 'MySpineFacts.h',
        'AxmolFacts.h', 'MyAxmolFacts.h', 'ImguiFacts.h', 'MyImguiFacts.h',
        'myaxmol/Query.h', 'spine-data/Query.h', 'myimgui/Query.h',
        'axmol.hpp', 'axmol.h.extra', 'imgui_internal.h.extra', 'imgui_impl_notes.txt'
    )
    # Each case must report exactly the engine rule at the original line number.
    foreach ($scope in @('core', 'sim')) {
        $file = [System.IO.FileInfo]::new((Join-Path $mugenRoot "$scope/Fixture.h"))
        foreach ($header in $engineHeaders) {
            foreach ($prefix in @('', '../vendor/', './deps/../../vendor/')) {
                foreach ($separator in @('/', '\')) {
                    $includePath = ($prefix + $header).Replace('/', $separator)
                    foreach ($style in @('quote', 'angle')) {
                        $include = if ($style -eq 'quote') { '#include "' + $includePath + '"' } else { '# include <' + $includePath + '>' }
                        $script:Violations.Clear()
                        Test-ForbiddenTokens $file @('', $include)
                        $expected = ':2: core/sim include axmol|spine|imgui'
                        if ($script:Violations.Count -ne 1 -or -not $script:Violations[0].EndsWith($expected)) {
                            throw "Engine include fixture was not rejected correctly: $scope $include"
                        }
                    }
                }
            }
        }
        foreach ($header in $ownedHeaders) {
            foreach ($separator in @('/', '\')) {
                $includePath = ('../owned/' + $header).Replace('/', $separator)
                $script:Violations.Clear()
                Test-ForbiddenTokens $file @(('#include "' + $includePath + '"'), ('#include <' + $includePath + '>'))
                if ($script:Violations.Count -ne 0) { throw "Owned include fixture failed: $scope $includePath" }
            }
        }
        $script:Violations.Clear()
        Test-ForbiddenTokens $file @('#include "../vendor\spine/spine.h"')
        if ($script:Violations.Count -ne 1) { throw 'Mixed slash engine fixture was not rejected' }
    }
    foreach ($scope in @('avatar', 'conf', 'render')) {
        $file = [System.IO.FileInfo]::new((Join-Path $mugenRoot "$scope/Fixture.h"))
        $script:Violations.Clear()
        Test-ForbiddenTokens $file @('#include <axmol.h>', '#include "spine/spine.h"', '#include <imgui.h>')
        if ($script:Violations.Count -ne 0) { throw "Engine rule escaped core/sim scope: $scope" }
    }
    $file = [System.IO.FileInfo]::new((Join-Path $uiRoot 'Fixture.cpp'))
    $script:Violations.Clear()
    Test-ForbiddenTokens $file @('#include <axmol.h>', '#include "spine/spine.h"', '#include <imgui.h>')
    if ($script:Violations.Count -ne 0) { throw 'Engine rule escaped core/sim scope: ui' }
    $file = [System.IO.FileInfo]::new((Join-Path $mugenRoot 'conf/Fixture.h'))
    $script:Violations.Clear()
    Test-ForbiddenTokens $file @('#include "mugen/avatar/data/SpineAssetQuery.h"')
    if ($script:Violations.Count -ne 0) { throw 'Conf owned include fixture failed' }
    Test-ForbiddenTokens $file @('#include "mugen/sim/Components.h"')
    if ($script:Violations.Count -ne 1 -or -not $script:Violations[0].EndsWith(':1: conf include sim')) {
        throw 'Conf include sim fixture was not rejected correctly'
    }
    $file = [System.IO.FileInfo]::new((Join-Path $renderRoot 'Fixture.cpp'))
    $script:Violations.Clear()
    Test-PresentationBoundary $file @('#include "mugen/sim/view/Fixture.h"')
    if ($script:Violations.Count -ne 0) { throw 'Render public view fixture failed' }
    Test-PresentationBoundary $file @('#include "mugen/sim/Components.h"')
    if ($script:Violations.Count -ne 1 -or $script:Violations[0] -notlike '*:1: P-7 render/ui include of sim internals; include chain: mugen/render/Fixture.cpp:1 -> "mugen/sim/Components.h"') {
        throw 'Render sim internals fixture was not rejected correctly'
    }

    function Set-BoundaryFixtureHeader {
        param([string]$Path, [string[]]$Lines)
        $script:BoundaryFixtureSources[(Get-BoundaryKey (Join-Path $sourceRoot $Path))] = $Lines
    }
    function Assert-BoundaryFixture {
        param([string]$Name, [string]$Path, [string[]]$Lines, [string]$Rule = '',
              [int]$Line = 1, [string[]]$Chain = @(), [int]$Count = 1, [switch]$Public)
        $fixtureFile = [System.IO.FileInfo]::new((Join-Path $sourceRoot $Path))
        $script:Violations.Clear()
        if ($Public) { Test-PublicViewBoundary $fixtureFile $Lines }
        else { Test-PresentationBoundary $fixtureFile $Lines }
        if (-not $Rule) { $Count = 0 }
        if ($script:Violations.Count -ne $Count) { throw "$Name expected $Count diagnostics: $($script:Violations -join '; ')" }
        if ($Count -eq 0) { return }
        $nativePath = ('Source/' + $Path).Replace('/', [System.IO.Path]::DirectorySeparatorChar)
        $expected = $nativePath + ':' + $Line + ': ' + $Rule
        if (-not $script:Violations[0].StartsWith($expected, [System.StringComparison]::Ordinal)) {
            throw "$Name wrong rule/path/line: $($script:Violations[0])"
        }
        foreach ($edge in $Chain) {
            if (-not $script:Violations[0].Contains($edge)) { throw "$Name missing include-chain edge: $edge" }
        }
    }

    Set-BoundaryFixtureHeader 'audit/Public.h' @('#include <mugen/sim/World.h>', '#include "mugen/sim/skill/LoadoutRules.h"')
    Set-BoundaryFixtureHeader 'audit/Nested.h' @('#include "Internal.h"')
    Set-BoundaryFixtureHeader 'audit/Internal.h' @('#pragma once', '#include <mugen/sim/./Components.h>')
    Set-BoundaryFixtureHeader 'audit/CycleA.h' @('#include "CycleB.h"')
    Set-BoundaryFixtureHeader 'audit/CycleB.h' @('#include "CycleA.h"')
    Set-BoundaryFixtureHeader 'mugen/avatar/render/Engine.h' @('#include <axmol.h>')
    Set-BoundaryFixtureHeader 'audit/Engine.h' @('#include <spine_3_4/SkeletonAnimation.h>')
    Set-BoundaryFixtureHeader 'mugen/core/StdC.h' @('#ifdef RUNTIME_IN_AXMOL', '#include "axmol.h"', '#endif')
    Set-BoundaryFixtureHeader 'audit/Bridge.h' @('#include "mugen/core/StdC.h"')
    foreach ($root in @('mugen/render', 'mugen/avatar/render', 'ui')) {
        $path = "$root/Fixture.cpp"
        $relative = [System.IO.Path]::GetRelativePath((Join-Path $sourceRoot $root), (Join-Path $simRoot 'view/Fixture.h')).Replace('\', '/')
        foreach ($include in @('#include "mugen/sim/view/Fixture.h"', '#include <mugen/sim/view/Fixture.h>',
            ('#include "' + $relative + '"'), '#include "mugen\sim/./view\../view/Fixture.h"')) {
            Assert-BoundaryFixture "FacadeForms:${root}:$include" $path @($include)
        }
        Assert-BoundaryFixture "FacadeWrapper:$root" $path @('#include "audit/Public.h"')
        foreach ($include in @('#include "mugen/sim/Components.h"', '#include <mugen/sim/./Components.h>',
            ('#include "' + $relative.Replace('view/Fixture.h', './Components.h') + '"'))) {
            Assert-BoundaryFixture "InternalForms:${root}:$include" $path @('', $include) 'P-7 render/ui include of sim internals' 2 @("${root}/Fixture.cpp:2 ->")
        }
        Assert-BoundaryFixture "NestedWrapper:$root" $path @('', '#include <audit/Nested.h>') 'P-7 render/ui include of sim internals' 2 @(
            "${root}/Fixture.cpp:2 -> <audit/Nested.h>", 'audit/Nested.h:1 -> "Internal.h"', 'audit/Internal.h:2 -> <mugen/sim/./Components.h>')
        Assert-BoundaryFixture "RendererEnginePermission:$root" $path @('#include <axmol.h>', '#include "audit/Engine.h"')
        Assert-BoundaryFixture "BenignCycle:$root" $path @('#include "audit/CycleA.h"')
        Assert-BoundaryFixture "OwnedSpineAssetQuery:$root" $path @('#include "mugen/avatar/data/SpineAssetQuery.h"')
    }
    Set-BoundaryFixtureHeader 'audit/CycleB.h' @('#include "CycleA.h"', '#include "mugen/sim/Components.h"')
    Assert-BoundaryFixture 'ForbiddenCycle' 'ui/Fixture.cpp' @('#include "audit/CycleA.h"') 'P-7 render/ui include of sim internals' 1 @(
        'ui/Fixture.cpp:1 -> "audit/CycleA.h"', 'audit/CycleA.h:1 -> "CycleB.h"', 'audit/CycleB.h:2 -> "mugen/sim/Components.h"')
    Assert-BoundaryFixture 'AvatarRenderWrapper' 'mugen/avatar/Fixture.cpp' @('#include "render/Engine.h"') 'avatar reaches presentation header'
    Assert-BoundaryFixture 'AvatarOwnedSpineAssetQuery' 'mugen/avatar/Fixture.cpp' @('#include "mugen/avatar/data/SpineAssetQuery.h"')
    Assert-BoundaryFixture 'AvatarEngineWrapper' 'mugen/avatar/Fixture.cpp' @('#include "audit/Engine.h"') 'avatar reaches engine header' 1 @('audit/Engine.h:1 -> <spine_3_4/SkeletonAnimation.h>')
    foreach ($header in $engineHeaders) {
        Assert-BoundaryFixture "AvatarEngineFamily:$header" 'mugen/avatar/Fixture.cpp' @(( '#include <' + $header + '>')) 'avatar reaches engine header'
    }
    Assert-BoundaryFixture 'ExactStdCBridge' 'mugen/avatar/Fixture.cpp' @('#include "audit/Bridge.h"')
    Set-BoundaryFixtureHeader 'mugen/core/StdC.h' @('#include "axmol.h"', '#include <axmol/base/Director.h>')
    Assert-BoundaryFixture 'AdjacentStdCEdge' 'mugen/avatar/Fixture.cpp' @('#include "audit/Bridge.h"') 'avatar reaches engine header' 1 @(
        'audit/Bridge.h:1 -> "mugen/core/StdC.h"', 'mugen/core/StdC.h:2 -> <axmol/base/Director.h>')
    Set-BoundaryFixtureHeader 'audit/StdC.h' @('#include "axmol.h"')
    Assert-BoundaryFixture 'BridgeOwnerExact' 'mugen/avatar/Fixture.cpp' @('#include "audit/StdC.h"') 'avatar reaches engine header'
    # Reachability deliberately checks every conditional arm. It neither
    # evaluates nor claims to expand macros, including headless/OLUA guards.
    foreach ($guard in @('RUNTIME_IN_AXMOL', 'OLUA_AUTOCONF')) {
        Assert-BoundaryFixture "ConditionalEngineArm:$guard" 'mugen/avatar/Fixture.cpp' @(
            "#ifdef $guard", '#include <axmol.h>', '#else', '#include <vector>', '#endif') 'avatar reaches engine header' 2
    }
    Assert-BoundaryFixture 'SystemExternal' 'ui/Fixture.cpp' @('#include <vector>', '#include <stdint.h>', '#include <fmt/format.h>')
    Assert-BoundaryFixture 'MacroOperand' 'ui/Fixture.cpp' @('', '#include PROJECT_HEADER') 'unsupported include operand' 2 @('ui/Fixture.cpp:2 -> PROJECT_HEADER')
    Assert-BoundaryFixture 'IncludeNext' 'ui/Fixture.cpp' @('#include_next <vector>') 'unsupported include operand'
    Assert-BoundaryFixture 'UnresolvedProject' 'ui/Fixture.cpp' @('#include <mugen/missing/Header.h>') 'unresolved project include'
    Assert-BoundaryFixture 'UnknownExternal' 'ui/Fixture.cpp' @('#include <unreviewed/Header.h>') 'unresolved external include requires review'
    Assert-BoundaryFixture 'AbsoluteEscape' 'ui/Fixture.cpp' @('#include "/outside/Header.h"') 'absolute or invalid include escape'
    Assert-BoundaryFixture 'ParentEscape' 'ui/Fixture.cpp' @('#include "../../../../outside/Header.h"') 'unresolved include or source-root escape'
    Assert-BoundaryFixture 'StandardNameEscape' 'ui/Fixture.cpp' @('#include <../vector>') 'unresolved include or source-root escape'
    Set-BoundaryFixtureHeader 'ui/Ambiguous.h' @('#pragma once')
    Set-BoundaryFixtureHeader 'Ambiguous.h' @('#pragma once')
    Assert-BoundaryFixture 'AmbiguousRoots' 'ui/Fixture.cpp' @('#include "Ambiguous.h"') 'ambiguous include roots'
    Assert-BoundaryFixture 'RealDependencyRoots' 'ui/Fixture.cpp' @('#include "2d/DrawNode.h"',
        '#include <base/Macros.h>', '#include <fairygui/FairyGUI.h>', '#include "GLoader3D.h"',
        '#include "display/FUISprite.h"', '#include <ft2build.h>', '#include FT_FREETYPE_H')
    Assert-BoundaryFixture 'AvatarBareEngineHeader' 'mugen/avatar/Fixture.cpp' @('#include "base/Macros.h"') 'avatar reaches engine header'
    Assert-BoundaryFixture 'AvatarFairyGuiHeader' 'mugen/avatar/Fixture.cpp' @('#include "GLoader3D.h"') 'avatar reaches engine header'
    Assert-BoundaryFixture 'MissingVendorFile' 'ui/Fixture.cpp' @('#include <fmt/missing.h>') 'unresolved external include requires review'
    Assert-BoundaryFixture 'MissingEngineFile' 'ui/Fixture.cpp' @('#include "base/Missing.h"') 'unresolved project include'
    Assert-BoundaryFixture 'ActualSpineAndImGuiRoots' 'ui/Fixture.cpp' @('#include "spine/Atlas.h"',
        '#include <spine/Skeleton.h>', '#include "spine/spine-axmol.h"', '#include "imgui.h"', '#include <imgui_internal.h>')
    Assert-BoundaryFixture 'MissingSpineRuntimeHeader' 'ui/Fixture.cpp' @('#include "spine/Missing.h"') 'unresolved project include'
    Assert-BoundaryFixture 'MissingSpineAdapterHeader' 'ui/Fixture.cpp' @('#include "spine/missing-axmol.h"') 'unresolved project include'
    Assert-BoundaryFixture 'MissingImGuiHeader' 'ui/Fixture.cpp' @('#include "imgui_missing.h"') 'unresolved project include'
    $imguiTarget = Get-BoundaryKey (Join-Path $fixtureEngine 'extensions/ImGui/src/ImGui/imgui.h')
    $script:BoundaryFixtureSources.Remove($imguiTarget)
    Assert-BoundaryFixture 'MissingActualImGuiHeader' 'ui/Fixture.cpp' @('#include "imgui.h"') 'unresolved project include'
    $script:BoundaryFixtureSources[$imguiTarget] = @('#pragma once')
    Set-BoundaryFixtureHeader 'imgui.h' @('#pragma once')
    Assert-BoundaryFixture 'ImGuiProjectDependencyAmbiguity' 'ui/Fixture.cpp' @('#include "imgui.h"') 'ambiguous include roots'
    $script:BoundaryFixtureSources.Remove((Get-BoundaryKey (Join-Path $sourceRoot 'imgui.h')))
    Assert-BoundaryFixture 'AvatarActualSpineRuntime' 'mugen/avatar/Fixture.cpp' @('#include "spine/Atlas.h"') 'avatar reaches engine header'
    Assert-BoundaryFixture 'AvatarActualSpineAdapter' 'mugen/avatar/Fixture.cpp' @('#include "spine/spine-axmol.h"') 'avatar reaches engine header'
    Assert-BoundaryFixture 'AvatarActualImGui' 'mugen/avatar/Fixture.cpp' @('#include "imgui.h"') 'avatar reaches engine header'
    Assert-BoundaryFixture 'MissingFreeTypeTarget' 'ui/Fixture.cpp' @('#include <freetype/missing.h>') 'unresolved external include requires review'
    $freeTypeTarget = Get-BoundaryKey (Join-Path $fixtureEngine '3rdparty/freetype/include/freetype/freetype.h')
    $script:BoundaryFixtureSources.Remove($freeTypeTarget)
    Assert-BoundaryFixture 'MacroMissingTarget' 'ui/Fixture.cpp' @('#include FT_FREETYPE_H') 'unresolved project include'
    $script:BoundaryFixtureSources[$freeTypeTarget] = @('#pragma once')
    $script:BoundaryFixtureSources.Remove($script:BoundaryFreeTypeHeader)
    Assert-BoundaryFixture 'MacroMissingTrustedDefinition' 'ui/Fixture.cpp' @('#include FT_FREETYPE_H') 'unsupported include operand'
    $script:BoundaryFixtureSources[$script:BoundaryFreeTypeHeader] = @('#define FT_FREETYPE_H PROJECT_HEADER')
    Assert-BoundaryFixture 'MacroNonLiteralDefinition' 'ui/Fixture.cpp' @('#include FT_FREETYPE_H') 'unsupported include operand'
    $script:BoundaryFixtureSources[$script:BoundaryFreeTypeHeader] = @('#define FT_FREETYPE_H </outside/Header.h>')
    Assert-BoundaryFixture 'MacroAbsoluteEscape' 'ui/Fixture.cpp' @('#include FT_FREETYPE_H') 'absolute or invalid include escape'
    $script:BoundaryFixtureSources[$script:BoundaryFreeTypeHeader] = @('#define FT_FREETYPE_H <freetype/freetype.h>')
    Assert-BoundaryFixture 'ProjectMacroCannotGrantTrust' 'ui/Fixture.cpp' @('#define PROJECT_HEADER <axmol.h>', '#include PROJECT_HEADER') 'unsupported include operand' 2
    $macroMutationRule = 'project mutation of trusted include macro FT_FREETYPE_H'
    Assert-BoundaryFixture 'TrustedMacroProjectDefine' 'ui/Fixture.cpp' @('#define FT_FREETYPE_H <mugen/sim/Components.h>',
        '#include <ft2build.h>', '#include FT_FREETYPE_H') $macroMutationRule
    Assert-BoundaryFixture 'TrustedMacroProjectUndef' 'ui/Fixture.cpp' @('#undef FT_FREETYPE_H',
        '#include <ft2build.h>', '#include FT_FREETYPE_H') $macroMutationRule
    Set-BoundaryFixtureHeader 'audit/FreeTypeOverride.h' @('#define FT_FREETYPE_H <mugen/sim/Components.h>')
    Assert-BoundaryFixture 'TrustedMacroWrapperDefine' 'ui/Fixture.cpp' @('', '#include "audit/FreeTypeOverride.h"',
        '#include <ft2build.h>', '#include FT_FREETYPE_H') $macroMutationRule 2 @(
        'ui/Fixture.cpp:2 -> "audit/FreeTypeOverride.h"', 'audit/FreeTypeOverride.h:1 -> #define FT_FREETYPE_H')
    Set-BoundaryFixtureHeader 'audit/FreeTypeOverride.h' @('#undef FT_FREETYPE_H', '#define FT_FREETYPE_H <mugen/sim/Components.h>')
    Assert-BoundaryFixture 'TrustedMacroWrapperUndefRedefine' 'ui/Fixture.cpp' @('#include "audit/FreeTypeOverride.h"',
        '#include <ft2build.h>', '#include FT_FREETYPE_H') $macroMutationRule -Count 2
    Assert-BoundaryFixture 'TrustedMacroPublicDefine' 'mugen/sim/view/Fixture.h' @('#define FT_FREETYPE_H <mugen/sim/Components.h>',
        '#include FT_FREETYPE_H') $macroMutationRule -Public
    Assert-BoundaryFixture 'TrustedMacroContinuedDefine' 'ui/Fixture.cpp' @('#define \',
        ' FT_FREETYPE_H <mugen/sim/Components.h>', '#include FT_FREETYPE_H') $macroMutationRule
    Assert-BoundaryFixture 'TrustedMacroLiteralControls' 'ui/Fixture.cpp' @('// #undef FT_FREETYPE_H',
        'auto s = R"x(', '#define FT_FREETYPE_H <mugen/sim/Components.h>', ')x";',
        '#include <ft2build.h>', '#include FT_FREETYPE_H')
    Assert-BoundaryFixture 'TrustedMacroVendorDefinitionAllowed' 'ui/Fixture.cpp' @(
        '#include <freetype/config/ftheader.h>', '#include <ft2build.h>', '#include FT_FREETYPE_H')
    Set-BoundaryFixtureHeader 'mugen/sim/World.h' @('#include "Components.h"', '#define FT_FREETYPE_H <mugen/sim/Components.h>')
    Assert-BoundaryFixture 'TrustedMacroWorldFacadeDefine' 'ui/Fixture.cpp' @('#include "mugen/sim/World.h"',
        '#include FT_FREETYPE_H') $macroMutationRule 1 @('mugen/sim/World.h:2 -> #define FT_FREETYPE_H')
    Set-BoundaryFixtureHeader 'mugen/sim/input/Fixture.h' @('#undef FT_FREETYPE_H', '#include "mugen/sim/Components.h"')
    Assert-BoundaryFixture 'TrustedMacroInputFacadeUndef' 'ui/Fixture.cpp' @('#include "mugen/sim/input/Fixture.h"',
        '#include FT_FREETYPE_H') $macroMutationRule 1 @('mugen/sim/input/Fixture.h:1 -> #undef FT_FREETYPE_H')
    Set-BoundaryFixtureHeader 'audit/FreeTypeFacade.h' @('#include "mugen/sim/World.h"', '#include "mugen/sim/input/Fixture.h"')
    Assert-BoundaryFixture 'TrustedMacroWrapperFacades' 'ui/Fixture.cpp' @('', '#include "audit/FreeTypeFacade.h"',
        '#include <ft2build.h>', '#include FT_FREETYPE_H') $macroMutationRule 2 @('ui/Fixture.cpp:2 -> "audit/FreeTypeFacade.h"') -Count 2
    Assert-BoundaryFixture 'TrustedMacroRepeatedFacadeOnce' 'ui/Fixture.cpp' @('#include "mugen/sim/World.h"',
        '#include "mugen/sim/World.h"', '#include FT_FREETYPE_H') $macroMutationRule 2 -Count 1
    Set-BoundaryFixtureHeader 'mugen/sim/World.h' @('#include "Components.h"')
    Set-BoundaryFixtureHeader 'mugen/sim/input/Fixture.h' @('#include "mugen/sim/Components.h"')
    Assert-BoundaryFixture 'NormalFacadeMacroControls' 'ui/Fixture.cpp' @('#include "audit/FreeTypeFacade.h"',
        '#include <ft2build.h>', '#include FT_FREETYPE_H')
    Set-BoundaryFixtureHeader 'mugen/sim/Components.h' @('#undef FT_FREETYPE_H')
    Assert-BoundaryFixture 'TrustedMacroFacadeOwnedDependency' 'ui/Fixture.cpp' @('#include "mugen/sim/World.h"',
        '#include FT_FREETYPE_H') $macroMutationRule 1 @('mugen/sim/World.h:1 -> "Components.h"',
        'mugen/sim/Components.h:1 -> #undef FT_FREETYPE_H')
    Set-BoundaryFixtureHeader 'mugen/sim/Components.h' @('#include "audit/MacroLeaf.h"')
    Set-BoundaryFixtureHeader 'audit/MacroLeaf.h' @('#define FT_FREETYPE_H <mugen/sim/Components.h>')
    Assert-BoundaryFixture 'TrustedMacroFacadeTwoLevels' 'ui/Fixture.cpp' @('#include "mugen/sim/World.h"',
        '#include FT_FREETYPE_H') $macroMutationRule 1 @('mugen/sim/Components.h:1 -> "audit/MacroLeaf.h"',
        'audit/MacroLeaf.h:1 -> #define FT_FREETYPE_H')
    Set-BoundaryFixtureHeader 'audit/MacroLeaf.h' @('#include "mugen/sim/World.h"', '#undef FT_FREETYPE_H')
    Assert-BoundaryFixture 'TrustedMacroFacadeCycle' 'ui/Fixture.cpp' @('#include "mugen/sim/World.h"',
        '#include FT_FREETYPE_H') $macroMutationRule 1 @('audit/MacroLeaf.h:2 -> #undef FT_FREETYPE_H')
    Assert-BoundaryFixture 'TrustedMacroFacadeRepeatedOwnedPath' 'ui/Fixture.cpp' @('#include "mugen/sim/World.h"',
        '#include "mugen/sim/input/Fixture.h"', '#include FT_FREETYPE_H') $macroMutationRule 2 -Count 1
    Set-BoundaryFixtureHeader 'audit/MacroLeaf.h' @('#include "mugen/sim/World.h"')
    Assert-BoundaryFixture 'NormalFacadeOwnedCycle' 'ui/Fixture.cpp' @('#include "audit/FreeTypeFacade.h"',
        '#include <ft2build.h>', '#include FT_FREETYPE_H')
    # LIFO visits World's macro-only subtree first. The same owned wrapper must
    # still receive ordinary P-7 checking when later reached outside the facade.
    Set-BoundaryFixtureHeader 'audit/ModeWrapper.h' @('#include "mugen/sim/Components.h"')
    Set-BoundaryFixtureHeader 'mugen/sim/World.h' @('#include "audit/ModeWrapper.h"')
    Set-BoundaryFixtureHeader 'mugen/sim/Components.h' @('#pragma once')
    Assert-BoundaryFixture 'MacroModeCannotSkipNormalPolicy' 'ui/Fixture.cpp' @('#include "audit/ModeWrapper.h"',
        '#include "mugen/sim/World.h"') 'P-7 render/ui include of sim internals' 1 @('audit/ModeWrapper.h:1 -> "mugen/sim/Components.h"')
    Set-BoundaryFixtureHeader 'mugen/sim/World.h' @('#include "Components.h"')
    Set-BoundaryFixtureHeader 'base/Macros.h' @('#pragma once')
    Assert-BoundaryFixture 'ProjectDependencyAmbiguity' 'ui/Fixture.cpp' @('#include "base/Macros.h"') 'ambiguous include roots'
    $script:BoundaryFixtureSources.Remove((Get-BoundaryKey (Join-Path $sourceRoot 'base/Macros.h')))
    Set-BoundaryFixtureHeader 'audit/DependencyAndInternal.h' @('#include "base/Macros.h"', '#include "mugen/sim/Components.h"')
    Assert-BoundaryFixture 'DependencyDoesNotStopProjectTraversal' 'ui/Fixture.cpp' @('#include "audit/DependencyAndInternal.h"') 'P-7 render/ui include of sim internals'
    Assert-BoundaryFixture 'PublicDependencyDoesNotHideInternal' 'mugen/sim/view/Fixture.h' @('#include "audit/DependencyAndInternal.h"') 'M24 public boundary exposes sim implementation' -Public
    Set-BoundaryFixtureHeader 'mugen/conf/SkillEntryKey.h' @('#pragma once')
    Assert-BoundaryFixture 'PublicIdentityHeader' 'mugen/sim/debug/DebugCommands.h' @('#include "mugen/conf/SkillEntryKey.h"') -Public
    Set-BoundaryFixtureHeader 'mugen/sim/input/InputTypes.h' @('#pragma once')
    Set-BoundaryFixtureHeader 'audit/RuntimeSkillKey.h' @('#include "mugen/conf/SkillEntryKey.h"', '#include "mugen/sim/input/InputTypes.h"')
    Assert-BoundaryFixture 'PublicRuntimeSkillKeyStillRejected' 'mugen/sim/debug/DebugCommands.h' @('#include "audit/RuntimeSkillKey.h"') 'M24 public boundary exposes sim implementation' -Public
    Assert-BoundaryFixture 'ContinuedDirective' 'ui/Fixture.cpp' @('#include \', ' <mugen/sim/Components.h>') 'P-7 render/ui include of sim internals' 1

    foreach ($member in @('ecs', 'buffChain')) {
        foreach ($op in @('.', '->')) {
            Assert-BoundaryFixture "MultilineNamedAccess:$op$member" 'ui/Fixture.cpp' @('', ('world' + $op), $member, '();') ("P-7 presentation named access $member") 2
        }
    }
    $literalControls = @(
        '// world.ecs();', '/* world->buffChain(); */',
        'auto a = "escaped \" world.ecs()";', 'auto b = u8"world->buffChain()";',
        'auto c = L''x'';', 'auto d = U"world.ecs()";',
        'auto raw = u8R"tag(world.ecs()', '#include "mugen/sim/Components.h"', ')tag";',
        'auto continued = "world->buffChain()\', '#include <mugen/sim/Components.h>', '";',
        '#define NAMED_TEXT "world.ecs()" \', ' "world->buffChain()"',
        'world.ecsFacts(); world.buffChainState(); auto n = 1''000;')
    Assert-BoundaryFixture 'LiteralCommentDirectiveControls' 'ui/Fixture.cpp' $literalControls
    Assert-BoundaryFixture 'LiteralThenRealAccess' 'ui/Fixture.cpp' ($literalControls + @('world.', 'ecs();')) 'P-7 presentation named access ecs' ($literalControls.Count + 1)
    Assert-BoundaryFixture 'RawThenRealInclude' 'ui/Fixture.cpp' @('auto s = R"x(', '#include "ignored.h"', ')x";', '#include <mugen/sim/Components.h>') 'P-7 render/ui include of sim internals' 4
    Assert-BoundaryFixture 'MacroBodyNamedAccess' 'ui/Fixture.cpp' @('#define DIRECT(w) \', ' w-> \', ' buffChain();') 'P-7 presentation named access buffChain' 2
    Assert-BoundaryFixture 'PublicCommandMutableAllowed' 'mugen/sim/town/TownCommands.h' @('void command(World& world);') -Public
    Assert-BoundaryFixture 'PublicViewConstForms' 'mugen/sim/view/Fixture.h' @('void a(const', ' World&); void b(World const &);', 'auto s = "World&";') -Public
    Assert-BoundaryFixture 'PublicViewMutableForbidden' 'mugen/sim/view/Fixture.h' @('void read(', 'World & world);') 'M24 view headers must not expose mutable World' -Public
    Assert-BoundaryFixture 'PublicCommandAlternateInternal' 'mugen/sim/town/TownCommands.h' @('#include <../Components.h>') 'M24 public boundary exposes sim implementation' -Public
    Assert-BoundaryFixture 'PublicViewWrapperInternal' 'mugen/sim/view/Fixture.h' @('#include "audit/Nested.h"') 'M24 public boundary exposes sim implementation' -Public
    Set-BoundaryFixtureHeader 'mugen/sim/skill/SkillEntryKey.h' @('#pragma once', '#include "mugen/conf/SkillEntryKey.h"', '#include "mugen/sim/input/InputTypes.h"')
    Assert-BoundaryFixture 'PublicCommandSharedSkillKeyAllowed' 'mugen/sim/debug/DebugCommands.h' @('#include <mugen/conf/SkillEntryKey.h>', 'void command(World&);') -Public
    Assert-BoundaryFixture 'PublicViewSharedSkillKeyAllowed' 'mugen/sim/view/HudView.h' @('#include <mugen/conf/SkillEntryKey.h>', 'std::optional<SkillEntryKey> entry;') -Public
    $skillKeyHelperChain = @(
        'mugen/sim/debug/DebugCommands.h:1 -> "mugen/sim/skill/SkillEntryKey.h"',
        'mugen/sim/skill/SkillEntryKey.h:3 -> "mugen/sim/input/InputTypes.h"')
    Assert-BoundaryFixture 'PublicCommandSkillMappingHelperRejected' 'mugen/sim/debug/DebugCommands.h' @('#include "mugen/sim/skill/SkillEntryKey.h"') 'M24 public boundary exposes sim implementation' 1 $skillKeyHelperChain -Public
    $viewSkillKeyHelperChain = @(
        'mugen/sim/view/HudView.h:1 -> "mugen/sim/skill/SkillEntryKey.h"',
        'mugen/sim/skill/SkillEntryKey.h:3 -> "mugen/sim/input/InputTypes.h"')
    Assert-BoundaryFixture 'PublicViewSkillMappingHelperRejected' 'mugen/sim/view/HudView.h' @('#include "mugen/sim/skill/SkillEntryKey.h"', 'std::optional<SkillEntryKey> entry;') 'M24 public boundary exposes sim implementation' 1 $viewSkillKeyHelperChain -Public
    # These old rules must still see literals; masking must never reach them.
    $script:Violations.Clear()
    Test-ForbiddenTokens ([System.IO.FileInfo]::new((Join-Path $simRoot 'Fixture.cpp'))) @('if (key == "S0") {}')
    if ($script:Violations.Count -ne 1 -or -not $script:Violations[0].EndsWith(':1: sim slot-letter string compare')) { throw 'LegacyLiteralSlotCompare changed' }
    $script:Violations.Clear()
    Test-ForbiddenTokens ([System.IO.FileInfo]::new((Join-Path $uiRoot 'Fixture.cpp'))) @('MG_LOG_E("错误");')
    if ($script:Violations.Count -ne 1 -or -not $script:Violations[0].EndsWith(':1: log macro argument contains Chinese')) { throw 'LegacyLiteralLog changed' }
    $script:Violations.Clear()
    Write-Output 'Literal reachability fixtures passed: facades, wrappers, cycles, engine bridge, unknown edges, named access, and literal controls.'
    Write-Output 'Engine include boundary fixtures passed: header families, owned names, and scope.'
    Write-Output 'M24 boundary fixtures passed: public positives and forbidden negatives.'
    Write-Output 'Dependency fixtures passed: real roots, trusted FreeType macro, missing files, ambiguity, and preserved project boundaries.'
    exit 0
}

Initialize-BoundaryDependencies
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
    if (Test-Path -LiteralPath $avatarRoot) {
        Add-UniqueFiles $fileList (Get-SourceFiles @($avatarRoot))
    }
}

$entrypoints = Get-SimEntrypoints
foreach ($file in $fileList) {
    $text = [System.IO.File]::ReadAllText($file.FullName)
    $lexed = Get-RuleLexedSource $text
    Test-CommentCitations $file $lexed.CommentLines
    $lines = $lexed.CodeLines
    $active = Get-ActiveLines $lines
    $checked = for ($i = 0; $i -lt $lines.Count; $i++) {
        if ($active[$i]) { $lines[$i] } else { '' }
    }
    # CastQuery keeps historical public World& signatures, but no mutable local World alias.
    if ($file.FullName -eq (Join-Path $simRoot 'skill/CastQuery.cpp')) {
        $queryCode = $checked -join "`n"
        $forbidden = '\bconst_cast\b|\brng\s*::|\bRandom\b|\bRngState\b|buff::rules::(fire|admit|remove|tick)\b|\.(push|add|remove|destroy|create|flushDestroyed)\s*(<|\()|\b(prepareCast|commitCast|beginCast|endCast|forceInterrupt)\s*\('
        if ($queryCode -match $forbidden) {
            Add-Violation $file.FullName 1 'CastQuery must not perform simulation writes or cast mutations'
        }
        if ($queryCode -match '(?m)^\s+(?!const\b)World\s*&\s*\w+\s*=') {
            Add-Violation $file.FullName 1 'CastQuery local World references must be const'
        }
        foreach ($helper in @('queryCastEntry', 'boundSkillForMod', 'skillCost', 'slotOf', 'hasSorderControl')) {
            $definitions = 0
            foreach ($unit in @('CastQuery.cpp', 'SkillRules.cpp')) {
                $unitText = [System.IO.File]::ReadAllText((Join-Path $simRoot "skill/$unit"))
                $unitCode = (Get-RuleLexedSource $unitText).CodeLines -join "`n"
                $definitions += [regex]::Matches($unitCode, "(?m)^\w+\s+$helper\([^;{}]*\)\s*\{").Count
            }
            if ($definitions -ne 1) {
                Add-Violation $file.FullName 1 "CastQuery shared helper must have exactly one definition: $helper"
            }
        }
    }
    Test-ForbiddenTokens $file $checked
    Test-SimSystemIsolation $file $checked $entrypoints
    Test-PresentationBoundary $file $lines
    Test-PublicViewBoundary $file $lines
}

if ((Get-ScopeParts).Count -eq 0) {
    foreach ($file in (Get-ServerSourceFiles)) {
        $text = [System.IO.File]::ReadAllText($file.FullName)
        $lexed = Get-RuleLexedSource $text -Rust:($file.Extension -eq '.rs')
        Test-CommentCitations $file $lexed.CommentLines
    }
}

if ($script:Violations.Count -gt 0) {
    $script:Violations | Sort-Object | ForEach-Object { Write-Output $_ }
    exit 1
}
exit 0

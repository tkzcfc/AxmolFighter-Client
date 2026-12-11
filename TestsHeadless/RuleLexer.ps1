function Get-RuleLexedSource {
    param(
        [AllowEmptyString()][string]$Text,
        [switch]$Rust
    )

    $normalized = $Text.Replace("`r`n", "`n").Replace("`r", "`n")
    $length = $normalized.Length
    $code = $normalized.ToCharArray()
    $comments = [char[]]::new($length)
    for ($j = 0; $j -lt $length; $j++) {
        if ($normalized[$j] -eq "`n") { $comments[$j] = [char]10 }
        else { $comments[$j] = [char]32 }
    }

    $cppRawStart = [regex]::new('\G(?:u8|u|U|L)?R"([^\s()\\]{0,16})\(')
    $rustRawStart = [regex]::new('\G(?:br|r)(#*)"')
    $i = 0
    while ($i -lt $length) {
        $ch = $normalized[$i]
        $next = if ($i + 1 -lt $length) { $normalized[$i + 1] } else { [char]0 }

        if ($ch -eq '/' -and ($next -eq '/' -or $next -eq '*')) {
            $start = $i
            $lineComment = $next -eq '/'
            $i += 2
            if ($lineComment) {
                while ($i -lt $length -and $normalized[$i] -ne "`n") { $i++ }
            }
            else {
                $depth = 1
                while ($i -lt $length -and $depth -gt 0) {
                    if ($i + 1 -lt $length -and $normalized[$i] -eq '*' -and $normalized[$i + 1] -eq '/') {
                        $depth--
                        $i += 2
                    }
                    elseif ($Rust -and $i + 1 -lt $length -and $normalized[$i] -eq '/' -and $normalized[$i + 1] -eq '*') {
                        $depth++
                        $i += 2
                    }
                    else { $i++ }
                }
            }
            for ($j = $start; $j -lt $i; $j++) {
                $comments[$j] = $normalized[$j]
                if ($normalized[$j] -ne "`n") { $code[$j] = [char]32 }
            }
            continue
        }

        # Raw strings terminate only at their exact delimiter, including hashes.
        $boundary = $i -eq 0 -or $normalized[$i - 1] -notmatch '[A-Za-z0-9_]'
        $raw = $null
        if ($boundary) {
            if ($Rust -and ($ch -eq 'r' -or $ch -eq 'b')) {
                $raw = $rustRawStart.Match($normalized, $i)
            }
            elseif (-not $Rust -and ($ch -eq 'R' -or $ch -eq 'u' -or $ch -eq 'U' -or $ch -eq 'L')) {
                $raw = $cppRawStart.Match($normalized, $i)
            }
        }
        if ($null -ne $raw -and $raw.Success) {
            $terminator = if ($Rust) { '"' + $raw.Groups[1].Value } else { ')' + $raw.Groups[1].Value + '"' }
            $end = $normalized.IndexOf($terminator, $i + $raw.Length, [System.StringComparison]::Ordinal)
            if ($end -lt 0) { $i = $length }
            else { $i = $end + $terminator.Length }
            continue
        }

        if ($ch -eq '"' -or (-not $Rust -and $ch -eq "'")) {
            $quote = $ch
            $i++
            while ($i -lt $length) {
                if ($normalized[$i] -eq '\') { $i += 2 }
                elseif ($normalized[$i] -eq $quote) { $i++; break }
                else { $i++ }
            }
            continue
        }

        # Rust lifetimes/labels have no closing quote after one scalar or escape.
        if ($Rust -and $ch -eq "'") {
            $end = $i + 1
            if ($end -lt $length -and $normalized[$end] -eq '\') {
                $end++
                if ($end -lt $length -and $normalized[$end] -eq 'u' -and $end + 1 -lt $length -and $normalized[$end + 1] -eq '{') {
                    $brace = $normalized.IndexOf('}', $end + 2)
                    if ($brace -ge 0) { $end = $brace + 1 }
                }
                elseif ($end -lt $length -and $normalized[$end] -eq 'x') { $end += 3 }
                else { $end++ }
            }
            elseif ($end -lt $length) {
                if ([char]::IsHighSurrogate($normalized[$end]) -and $end + 1 -lt $length -and [char]::IsLowSurrogate($normalized[$end + 1])) {
                    $end += 2
                }
                else { $end++ }
            }
            if ($end -lt $length -and $normalized[$end] -eq "'") {
                $i = $end + 1
                continue
            }
        }
        $i++
    }

    return [pscustomobject]@{
        CodeLines = ([string]::new($code)).Split([char]10)
        CommentLines = ([string]::new($comments)).Split([char]10)
    }
}

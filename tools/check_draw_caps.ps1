<#
.SYNOPSIS
    Assert the Debug Draw panel's mirrored caps still match the producer's.

.DESCRIPTION
    src/panels/DebugDrawPanel.cpp displays the drawing API's limits -- 512
    retained commands, 64 text slots, 64 polyline slots, 256 items per batch, a
    47-byte key, a 127-unit caption, the two coordinate bounds, and the ranges
    its sliders and tooltips state -- because a cap the user cannot see is a cap
    they discover by hitting it.

    Displaying them means copying them, and a copied constant drifts silently:
    the panel would go on confidently telling the user "512" long after the
    producer moved, and the number looks authoritative precisely because it is
    rendered by a debugger.

    Neither existing gate covers this. tools\check_protocol_doc.ps1 compares
    METHOD NAMES only -- it cannot see a cap. src\wire\ProtocolDocPins.h pins
    absolute offsets with the compiler, but it can only pin what lives in
    wire\, and the draw store is deliberately NOT in wire\: it is not in shared
    memory, it does not move kProtocolVersion, and overlay\DrawTypes.h carries
    game internals that must not be published. So this is a third gate in the
    same family, conditional on a producer checkout exactly as the others are.

    Two derived values are checked as derivations rather than as numbers, since
    that is what would actually be wrong if either moved:

      kMaxKeyBytes  == kMaxKeyChars    - 1   (the producer counts the NUL)
      kMaxTextUnits == kTextSlotChars  - 1   (likewise)

    Some limits are named constants in the panel and are compared by name. The
    rest are literals inside a slider call or a tooltip, and are found by
    pattern. A pattern that finds fewer places than expected, or finds a place
    it cannot read a value from, is a failure: a check that lost its target
    must not look like a check that passed.

    SKIPPED means there is no producer checkout at all. A checkout that is
    there but lacks one of the files read here is a failure.

    What this does NOT check, and why:

      Tables and rules, which need more than comparing a number:
        - kKindNames against ParseDrawKind, and kFontNames against
          ParseFontStyle: name tables, not limits.
        - ProjectColor's spellings against ProjectStateName. The panel falls
          back quietly on a name it does not know.
        - The panel's NeedsResolve against the producer's. The same rule, but
          written over strings here and over enums there.
        - The six auto-key formats (comp, npc, player, self, tile, area). The
          producer appends them piece by piece, so there is no format string to
          compare with.

      Names looked up by string, where a rename shows as a blank or a zero:
        - The 16 debug_draw_list item fields the panel reads. The producer
          writes 17: needs_resolve is not read. Also the reply's own items and
          total.
        - The 5 debug_draw_stats fields read by name: text_slots_used,
          poly_slots_used, dropped and resolve_failures through StatValue, and
          enabled in RefreshStats.
        - The space spelling "world", and the scope spellings "mine" and "all".

      Wording and derived numbers:
        - Three producer error strings repeated in panel copy: "world space
          does not support poly", "only world space takes a plane" and "w and h
          must be 1..4096". Only the numbers in the last one are checked.
        - Checked limits restated in other sentences: 256 items (twice) and 47
          bytes (twice) in the Batch and Limits tabs. The constants are checked,
          the sentences are not.
        - The 2-point polyline minimum, which the producer spells as 4 integers.
        - RefreshList's budget of 4 pages, which is only enough while the store
          cap is no more than 4 list pages.

      What the producer really enforces, which would mean following its code:
        - A second, stricter check beside the one that is read, such as an extra
          "p.thickness > 32". Only the known range checks are found.
        - A named constant that stays put while a different number is enforced
          where the limit is applied. This holds for every limit compared by
          name, the first 11 included.
        - Code under a false #if, which is read as if it were live. Comments are
          ignored.

.PARAMETER NxtLibraryRoot
    Path to the NXTLibrary checkout. Defaults to ../NXTLibrary relative to the
    repository root. Same default as tools/sync_wire.ps1.

.EXAMPLE
    .\tools\check_draw_caps.ps1
    .\tools\check_draw_caps.ps1 -NxtLibraryRoot D:\src\NXTLibrary
#>
[CmdletBinding()]
param(
    [string] $NxtLibraryRoot
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$repoRoot  = Split-Path -Parent $PSScriptRoot
$panelPath = Join-Path $repoRoot 'src\panels\DebugDrawPanel.cpp'

if (-not $NxtLibraryRoot)
{
    $NxtLibraryRoot = Join-Path (Split-Path -Parent $repoRoot) 'NXTLibrary'
}

if (-not (Test-Path -LiteralPath $panelPath))
{
    Write-Error "Required file not found: $panelPath"
}

# Is there a checkout at all? CMake passes "<NXTLIB_SRC>/..", and Windows
# resolves that to an existing directory even when NXTLIB_SRC does not exist, so
# the path as given cannot answer that. "<checkout>/src/.." asks about
# <checkout>: one that has lost its src is broken, not absent. Any other
# "<path>/.." asks about <path>, because pointing NXTLIB_SRC at a missing path is
# the documented way to skip.
$producerProbe = $NxtLibraryRoot
if ($NxtLibraryRoot -match '^(.*[^\\/.])[\\/]+\.\.[\\/]*$')
{
    $producerProbe = $Matches[1]
    if ((Split-Path -Leaf $producerProbe) -eq 'src')
    {
        # Joining ".." would hit the same resolution, so cut the name off. A bare
        # "src" leaves nothing, which means the current directory.
        $producerProbe = $producerProbe -replace 'src$', ''
        if (-not $producerProbe)
        {
            $producerProbe = '.'
        }
    }
}
if (-not (Test-Path -LiteralPath $producerProbe))
{
    # SKIPPED, and it must not read as PASSED. The caller prints this line
    # verbatim on the success path precisely so that "nothing was checked" and
    # "everything checked out" cannot produce the same entry in the CMake log.
    Write-Host "SKIPPED - nothing was checked: no producer checkout at $NxtLibraryRoot"
    exit 0
}

# Every file a check reads, keyed by the short name the tables below use.
$sourcePaths = [ordered]@{
    'DebugDrawPanel.cpp' = $panelPath
    'DrawTypes.h'        = Join-Path $NxtLibraryRoot 'src\overlay\DrawTypes.h'
    'DrawStore.h'        = Join-Path $NxtLibraryRoot 'src\overlay\DrawStore.h'
    'DrawStore.cpp'      = Join-Path $NxtLibraryRoot 'src\overlay\DrawStore.cpp'
    'Handlers.cpp'       = Join-Path $NxtLibraryRoot 'src\rpc\Handlers.cpp'
    'Format.h'           = Join-Path $NxtLibraryRoot 'src\core\Format.h'
}

# The panel's non-UI half, once it exists. Any one sign of it makes both files
# required: either file, or an include naming the header in whatever form. One
# sign alone could change and quietly drop these checks.
$logicHeader = Join-Path $repoRoot 'src\panels\DebugDrawLogic.h'
$logicSource = Join-Path $repoRoot 'src\panels\DebugDrawLogic.cpp'
$hasLogicFiles = (Test-Path -LiteralPath $logicHeader) -or
    (Test-Path -LiteralPath $logicSource) -or
    [bool] (Select-String -LiteralPath $panelPath -Quiet `
        -Pattern '^\s*#\s*include\s*[<"][^>"]*\bDebugDrawLogic\.h\s*[>"]')
if ($hasLogicFiles)
{
    $sourcePaths['DebugDrawLogic.h']   = $logicHeader
    $sourcePaths['DebugDrawLogic.cpp'] = $logicSource
}

$missing = @($sourcePaths.Values | Where-Object { -not (Test-Path -LiteralPath $_ -PathType Leaf) })
if ($missing.Count -gt 0)
{
    Write-Host ""
    Write-Host "draw caps: cannot run, required file(s) not found:" -ForegroundColor Red
    foreach ($path in $missing)
    {
        Write-Host "  - $path" -ForegroundColor Red
    }
    Write-Host "  There is a producer checkout, so this is not a skip. Were they moved?" -ForegroundColor Red
    exit 1
}

# A C++ source as one string, without comments, and with adjacent string
# literals joined so that a sentence wrapped over two lines reads as one.
function Read-SourceText
{
    param([string] $Path)

    $text    = (Get-Content -LiteralPath $Path -Raw -Encoding UTF8) -replace "`r`n", "`n"
    # Matching literals first keeps a "//" inside a string from starting a
    # comment. The lookbehind leaves digit separators (1'000) alone.
    $literal = '"(?:\\.|[^"\\\n])*"|(?<![0-9A-Fa-f])''(?:\\.|[^''\\\n])+'''
    $text    = [regex]::Replace($text, "($literal)|//[^\n]*|/\*[\s\S]*?\*/", '$1')
    return $text -replace '"[ \t]*\n\s*"', ''
}

# Collect `constexpr <integer type> <name> = <expr>;` into name -> expression.
# Pointer and array constants are excluded by the type alternation, so the
# kind/font name tables never land here. A name defined twice with different
# values gets an expression Resolve-Constant refuses, not whichever came last.
function Read-IntConstants
{
    param([string] $Text)

    $table = @{}
    $pattern = '^\s*constexpr\s+(?:u?int(?:8|16|32|64)_t|unsigned\s+\w+|unsigned|int|DWORD)\s+(\w+)\s*=\s*([^;]+);'
    foreach ($line in ($Text -split "`n"))
    {
        $m = [regex]::Match($line, $pattern)
        if ($m.Success)
        {
            $name = $m.Groups[1].Value
            $expr = $m.Groups[2].Value.Trim()
            if ($table.ContainsKey($name) -and $table[$name] -ne $expr)
            {
                $expr = "$($table[$name]) <or> $expr"
            }
            $table[$name] = $expr
        }
    }
    return $table
}

# Evaluate the small expression grammar these constants actually use: decimal
# literals, references to other constants in the same table, `<<` and `*`.
# Anything else is an error rather than a guess -- a silently-zero evaluator
# would make every comparison below pass vacuously, which is the shape of bug
# this script exists to catch.
function Resolve-Constant
{
    param(
        [hashtable] $Table,
        [string]    $Name,
        [int]       $Depth = 0
    )

    if ($Depth -gt 8)
    {
        Write-Error "Constant '$Name' is recursive or too deeply nested to evaluate."
    }
    if (-not $Table.ContainsKey($Name))
    {
        return $null
    }

    $expr = $Table[$Name]
    # Strip a trailing comment and any cast-free parentheses.
    $expr = ($expr -replace '/\*.*?\*/', '').Trim()
    $expr = $expr.Trim('(', ')', ' ')

    $tokens = [regex]::Split($expr, '\s*(<<|\*)\s*')
    $values = @()
    $ops    = @()
    for ($i = 0; $i -lt $tokens.Count; $i++)
    {
        $t = $tokens[$i].Trim()
        if ($t -eq '<<' -or $t -eq '*')
        {
            $ops += $t
            continue
        }
        if ($t -match '^-?\d+$')
        {
            $values += [int64] $t
            continue
        }
        if ($t -match '^\w+$')
        {
            $nested = Resolve-Constant -Table $Table -Name $t -Depth ($Depth + 1)
            if ($null -eq $nested)
            {
                Write-Error "Constant '$Name': cannot resolve '$t' in expression '$expr'."
            }
            $values += $nested
            continue
        }
        Write-Error "Constant '$Name': unsupported expression '$expr' (token '$t')."
    }

    $acc = $values[0]
    for ($i = 0; $i -lt $ops.Count; $i++)
    {
        if ($ops[$i] -eq '<<') { $acc = $acc -shl [int] $values[$i + 1] }
        else                   { $acc = $acc * $values[$i + 1] }
    }
    return $acc
}

$sources   = @{}
$constants = @{}
foreach ($file in $sourcePaths.Keys)
{
    $sources[$file]   = Read-SourceText -Path $sourcePaths[$file]
    $constants[$file] = Read-IntConstants -Text $sources[$file]
}
$panelConsts   = $constants['DebugDrawPanel.cpp']
$producerTypes = $constants['DrawTypes.h']
$producerRpc   = $constants['Handlers.cpp']

# A parser that matched nothing must fail, not pass. These floors are floors,
# not counts to maintain.
$parseFloors = @(
    @{ What = 'panel';               Table = $panelConsts;   Min = 11 },
    @{ What = 'producer DrawTypes.h'; Table = $producerTypes; Min = 10 },
    @{ What = 'producer Handlers.cpp'; Table = $producerRpc;  Min = 2  }
)
foreach ($floor in $parseFloors)
{
    if ($floor.Table.Count -lt $floor.Min)
    {
        Write-Host ""
        Write-Host ("draw caps: parsed only {0} constant(s) from {1} (expected at least {2})" -f `
            $floor.Table.Count, $floor.What, $floor.Min) -ForegroundColor Red
        Write-Host "  The parser is broken, not the data." -ForegroundColor Red
        exit 1
    }
}

# panel constant -> how the producer spells the same quantity.
# `Adjust` is the producer-side correction: the two length caps count the NUL
# terminator on the producer side and do not on the wire.
$mappings = @(
    @{ Panel = 'kMaxDrawCmds';     Producer = 'kMaxDrawCmds';       From = 'types'; Adjust =  0; Note = 'retained commands' },
    @{ Panel = 'kMaxTextSlots';    Producer = 'kMaxTextSlots';      From = 'types'; Adjust =  0; Note = 'text slots' },
    @{ Panel = 'kMaxPolySlots';    Producer = 'kMaxPolySlots';      From = 'types'; Adjust =  0; Note = 'polyline slots' },
    @{ Panel = 'kMaxKeyBytes';     Producer = 'kMaxKeyChars';       From = 'types'; Adjust = -1; Note = 'key length, minus the NUL' },
    @{ Panel = 'kMaxTextUnits';    Producer = 'kTextSlotChars';     From = 'types'; Adjust = -1; Note = 'caption length, minus the NUL' },
    @{ Panel = 'kMaxScreenCoord';  Producer = 'kMaxDrawCoord';      From = 'types'; Adjust =  0; Note = 'screen coordinate bound' },
    @{ Panel = 'kMaxScreenExtent'; Producer = 'kMaxDrawExtent';     From = 'types'; Adjust =  0; Note = 'screen extent bound' },
    @{ Panel = 'kMaxWorldCoord';   Producer = 'kMaxWorldCoord';     From = 'types'; Adjust =  0; Note = 'world coordinate bound' },
    @{ Panel = 'kMaxWorldTile';    Producer = 'kMaxWorldTile';      From = 'types'; Adjust =  0; Note = 'world tile bound' },
    @{ Panel = 'kMaxBatchItems';   Producer = 'kDrawBatchMax';      From = 'rpc';   Adjust =  0; Note = 'items per batch' },
    @{ Panel = 'kListPageMax';     Producer = 'kDrawListPageMax';   From = 'rpc';   Adjust =  0; Note = 'list page limit' }
)

# Limits that at least one side writes as a literal, so their places have to be
# found first. `Producer` and `Panel` list where each fact is written down;
# `Logic` adds the places in the panel's non-UI half. A place is either a named
# constant (`Const`) or a pattern pair:
#
#   At    finds every spot that looks like this fact, loosely;
#   Read  must match from that same spot, and captures the value(s);
#   Min   is how many spots there are today. More is fine, fewer is a failure.
#
# At is looser than Read on purpose: a spot whose value stops being readable is
# then reported instead of passed over. `Adjust` is added to the captures, for a
# check that rejects 0 where the panel says "from 1".
$slider = '\b(?:Slider|Drag|Input)\w*\s*\((?=[^;]*\b{0}\b)'
$bounds = 'SliderInt\s*\(\s*"{0}"\s*,\s*&\w+\.{0}\s*,\s*(-?\d+)\s*,\s*(-?\d+)\s*\)'
$facts = @(
    @{
        Name     = 'points per polyline'
        Producer = @(
            @{ File = 'DrawTypes.h'; Const = 'kPolySlotPoints' }
        )
        Panel    = @(
            @{ File = 'DebugDrawPanel.cpp'; Const = 'kMaxPolyPairs' },
            @{ File = 'DebugDrawPanel.cpp'; Min = 1
               At   = '\bflat x,y pairs\b'
               Read = 'flat x,y pairs[^"]*? to (\d+) of them' }
        )
    },
    @{
        Name     = 'plane range'
        Producer = @(
            @{ File = 'Handlers.cpp'; Min = 1
               At   = '\bp\.plane\s*<'
               Read = 'p\.plane\s*<\s*(-?\d+)\s*\|\|\s*p\.plane\s*>\s*overlay::(kMaxPlane)\s*\)' },
            @{ File = 'DrawStore.cpp'; Min = 1
               At   = '\breq\.plane\s*<'
               Read = 'req\.plane\s*<\s*(-?\d+)\s*\|\|\s*req\.plane\s*>\s*(kMaxPlane)\s*\)' }
        )
        Panel    = @(
            @{ File = 'DebugDrawPanel.cpp'; Min = 4
               At   = $slider -f 'plane'
               Read = $bounds -f 'plane' }
        )
    },
    @{
        Name     = 'default ttl_ms'
        Producer = @(
            @{ File = 'DrawStore.h'; Const = 'kDefaultTtlMs' }
        )
        Panel    = @(
            @{ File = 'DebugDrawPanel.cpp'; Min = 1
               At   = '\bint\s+ttlMs\b'
               Read = 'int\s+ttlMs\s*=\s*(\d+)\s*;' },
            @{ File = 'DebugDrawPanel.cpp'; Min = 1
               At   = '\bwould default to\b'
               Read = 'would default to (\d+) ?ms\b' }
        )
        Logic    = @(
            @{ File = 'DebugDrawLogic.cpp'; Min = 1
               At   = '\bis read as omitted\b'
               Read = 'is read as omitted, so this gets the (\d+) ?ms default\b' }
        )
    },
    @{
        Name     = 'thickness range'
        Producer = @(
            @{ File = 'Handlers.cpp'; Min = 1
               At   = '\bp\.thickness\s*<'
               Read = 'p\.thickness\s*<\s*(\d+)\s*\|\|\s*p\.thickness\s*>\s*(\d+)\s*\)' },
            @{ File = 'DrawStore.cpp'; Min = 1; Adjust = @(1, 0)
               At   = '\breq\.thickness\s*(?:==|<)'
               Read = 'req\.thickness\s*==\s*(0)\s*\|\|\s*req\.thickness\s*>\s*(\d+)\s*\)' }
        )
        Panel    = @(
            @{ File = 'DebugDrawPanel.cpp'; Min = 1
               At   = $slider -f 'thickness'
               Read = $bounds -f 'thickness' }
        )
    },
    @{
        Name     = 'decimals range'
        Producer = @(
            @{ File = 'Handlers.cpp'; Min = 1
               At   = '\bdecimals\s*<'
               Read = 'decimals\s*<\s*(\d+)\s*\|\|\s*decimals\s*>\s*static_cast<int64_t>\(fmt::(kMaxDecimals)\)\s*\)' }
        )
        Panel    = @(
            @{ File = 'DebugDrawPanel.cpp'; Min = 1
               At   = $slider -f 'decimals'
               Read = $bounds -f 'decimals' }
        )
    },
    @{
        # Two copies in the producer: a literal region, and the region a key
        # resolves to. The back-references hold w and h to the same bounds.
        Name     = 'probe w and h range'
        Producer = @(
            @{ File = 'Handlers.cpp'; Min = 2; Adjust = @(1, 0)
               At   = '\b(?:out|req)\.w\s*<='
               Read = '(?<v>out|req)\.w\s*<=\s*(\d+)\s*\|\|\s*\k<v>\.h\s*<=\s*\1\s*\|\|\s*\k<v>\.w\s*>\s*(\d+)\s*\|\|\s*\k<v>\.h\s*>\s*\2\s*\)' }
        )
        Panel    = @(
            @{ File = 'DebugDrawPanel.cpp'; Min = 1
               At   = '\bw and h must be\b'
               Read = 'w and h must be (\d+)\.\.(\d+)' }
        )
    },
    @{
        Name     = 'sub-tiles per tile'
        Producer = @(
            @{ File = 'DrawTypes.h'; Const = 'kWireSubtilesPerTile' }
        )
        Panel    = @(
            @{ File = 'DebugDrawPanel.cpp'; Min = 1
               At   = '\bfixed-point\b'
               Read = 'fixed-point tile ?\* ?(\d+) ?\+ ?subtile\b' }
        )
        Logic    = @(
            @{ File = 'DebugDrawLogic.h'; Const = 'kSubtilesPerTile' }
        )
    },
    @{
        # The field's type and the range check are separate statements in the
        # producer, so widening either one alone is a mismatch.
        Name     = 'z range'
        Producer = @(
            @{ File = 'DrawTypes.h'; Min = 1
               At   = '\b[\w:]+\s+z\s*;'
               Read = '(u?int\d+_t)\s+z\s*;' },
            @{ File = 'DrawStore.h'; Min = 1
               At   = '\b[\w:]+\s+z\s*;'
               Read = '(u?int\d+_t)\s+z\s*;' },
            @{ File = 'Handlers.cpp'; Min = 1
               At   = '\bp\.z\s*<'
               Read = 'p\.z\s*<\s*(-?\w+)\s*\|\|\s*p\.z\s*>\s*(\w+)\s*\)' }
        )
        Panel    = @(
            @{ File = 'DebugDrawPanel.cpp'; Min = 1
               At   = '\bSigned \d+-bit\b'
               Read = 'Signed (\d+-bit)\b' },
            @{ File = 'DebugDrawPanel.cpp'; Min = 1
               At   = '\bOutside -?\d'
               Read = 'Outside (-?\d+)\.\.(-?\d+)' }
        )
    }
)

# One captured token as the number(s) it stands for. An integer type, or
# "16-bit", stands for its whole range. $null when it is none of these.
function Convert-Token
{
    param(
        [string] $File,
        [string] $Token
    )

    if ($Token -match '^-?\d+$')
    {
        return [bigint]::Parse($Token)
    }
    if ($Token -match '^(u?)int(\d+)_t$' -or $Token -match '^()(\d+)-bit$')
    {
        $bits = [int] $Matches[2]
        if ($Matches[1] -eq 'u')
        {
            return ([bigint] 0), ([bigint]::Pow(2, $bits) - 1)
        }
        $half = [bigint]::Pow(2, $bits - 1)
        return (-$half), ($half - 1)
    }
    if ($Token -match '^INT(\d+)_(MIN|MAX)$')
    {
        $half = [bigint]::Pow(2, [int] $Matches[1] - 1)
        if ($Matches[2] -eq 'MIN')
        {
            return -$half
        }
        return $half - 1
    }
    # A constant from this file, or from a header the producer's sources share.
    foreach ($table in @($constants[$File], $constants['DrawTypes.h'], $constants['Format.h']))
    {
        $value = Resolve-Constant -Table $table -Name $Token
        if ($null -ne $value)
        {
            return [bigint] $value
        }
    }
    return $null
}

# Every value found for one place, as objects with File, Value ("0..3" or
# "3000") and Text. Problems are added to $failures, named by fact.
function Read-Place
{
    param(
        [string]    $Fact,
        [hashtable] $Place
    )

    $file = $Place.File
    if ($Place.ContainsKey('Const'))
    {
        $value = Resolve-Constant -Table $constants[$file] -Name $Place.Const
        if ($null -eq $value)
        {
            $script:failures += "${Fact}: $($Place.Const) not found in $file -- was it renamed?"
            return
        }
        return [pscustomobject]@{ File = $file; Value = "$value"; Text = $Place.Const }
    }

    $text  = $sources[$file]
    $read  = [regex] "\G$($Place.Read)"
    $spots = [regex]::Matches($text, $Place.At)
    if ($spots.Count -lt $Place.Min)
    {
        $script:failures += ("{0}: found {1} of the expected {2} place(s) in {3} -- was one renamed or removed? (pattern: {4})" -f `
            $Fact, $spots.Count, $Place.Min, $file, $Place.At)
    }
    foreach ($spot in $spots)
    {
        $m       = $read.Match($text, $spot.Index)
        $numbers = @()
        if ($m.Success)
        {
            # .NET numbers named groups last, and a named one is not a value.
            for ($g = 1; $g -lt $m.Groups.Count; $g++)
            {
                if ($read.GroupNameFromNumber($g) -eq "$g")
                {
                    $numbers += @(Convert-Token -File $file -Token $m.Groups[$g].Value)
                }
            }
        }
        if ($numbers.Count -eq 0 -or $numbers -contains $null)
        {
            $length  = [Math]::Min(100, $text.Length - $spot.Index)
            $excerpt = $text.Substring($spot.Index, $length) -replace '\s+', ' '
            $script:failures += "${Fact}: cannot read the value in $file from: $excerpt"
            continue
        }
        if ($Place.ContainsKey('Adjust'))
        {
            for ($i = 0; $i -lt $numbers.Count; $i++)
            {
                $numbers[$i] += $Place.Adjust[$i]
            }
        }
        [pscustomobject]@{
            File  = $file
            Value = $numbers -join '..'
            Text  = $m.Value -replace '\s+', ' '
        }
    }
}

$failures = @()
$checked  = 0
foreach ($map in $mappings)
{
    $panelValue = Resolve-Constant -Table $panelConsts -Name $map.Panel
    if ($null -eq $panelValue)
    {
        $failures += "$($map.Panel): not found in src\panels\DebugDrawPanel.cpp -- was it renamed?"
        continue
    }

    $producerTable = if ($map.From -eq 'types') { $producerTypes } else { $producerRpc }
    $producerValue = Resolve-Constant -Table $producerTable -Name $map.Producer
    if ($null -eq $producerValue)
    {
        $failures += "$($map.Producer): not found in the producer -- was it renamed?"
        continue
    }

    $expected = $producerValue + $map.Adjust
    if ($panelValue -ne $expected)
    {
        $failures += ("{0} ({1}): panel says {2}, producer's {3} says {4}{5}" -f `
            $map.Panel, $map.Note, $panelValue, $map.Producer, $expected,
            $(if ($map.Adjust -ne 0) { " (= $($map.Producer) $($map.Adjust))" } else { '' }))
        continue
    }
    $checked++
}

foreach ($fact in $facts)
{
    $failuresBefore = $failures.Count
    $panelPlaces    = $fact.Panel
    if ($hasLogicFiles -and $fact.ContainsKey('Logic'))
    {
        $panelPlaces += $fact.Logic
    }

    $producerValues = @($fact.Producer | ForEach-Object { Read-Place -Fact $fact.Name -Place $_ })
    $panelValues    = @($panelPlaces   | ForEach-Object { Read-Place -Fact $fact.Name -Place $_ })
    if ($producerValues.Count -gt 0)
    {
        $expected = $producerValues[0]
        foreach ($place in $producerValues)
        {
            if ($place.Value -ne $expected.Value)
            {
                $failures += ("{0}: the producer disagrees with itself: {1} says {2} ({3}), {4} says {5} ({6})" -f `
                    $fact.Name, $expected.File, $expected.Value, $expected.Text,
                    $place.File, $place.Value, $place.Text)
            }
        }
        foreach ($place in $panelValues)
        {
            if ($place.Value -ne $expected.Value)
            {
                $failures += ("{0}: panel says {1} ({2}: {3}), producer's {4} says {5} ({6})" -f `
                    $fact.Name, $place.Value, $place.File, $place.Text,
                    $expected.File, $expected.Value, $expected.Text)
            }
        }
    }
    if ($failures.Count -eq $failuresBefore)
    {
        $checked++
    }
}

if ($failures.Count -gt 0)
{
    Write-Host ""
    Write-Host "The Debug Draw panel's caps have drifted from the producer, or could not be read:" -ForegroundColor Red
    foreach ($failure in $failures)
    {
        Write-Host "  - $failure" -ForegroundColor Red
    }
    Write-Host ""
    Write-Host "The panel DISPLAYS these numbers, so a stale one is a debugger" -ForegroundColor Yellow
    Write-Host "confidently reporting the wrong limit. The producer wins." -ForegroundColor Yellow
    exit 1
}

Write-Host "checked $checked fact(s) against the producer - all match"
exit 0

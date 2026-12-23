#Requires -Version 7
# Page-logic checks for the window (see README.md): copies the page (src/gui/ui) into a scratch
# folder with test.js loaded after app.js (and the save-to rules' case table, tests/saveto-cases.json,
# and Browse's selection table, selection-cases.json, as scripts before it) and the CSP meta removed,
# opens it in a headless Microsoft Edge with a profile of its own on a free DevTools port, reads the
# results (#test-out) over DevTools, replays the selection table and Settings' countdown box with real
# mouse and key input (Input.dispatchMouseEvent, Input.dispatchKeyEvent) in the same Edge, then closes that Edge (only
# the processes started with this profile).
# Prints the failures, the INFO lines and one summary line. Exit code: 0 every check passed,
# 1 a check failed or no result, 77 skipped (no Microsoft Edge).
[CmdletBinding()]
param(
    # Scratch folder for the page, the Edge profile and the screenshots; kept afterwards (the
    # profile in it is removed). Default: a new folder in the temp folder, removed afterwards.
    [string]$Work,
    # Keep the default scratch folder: the page and the screenshots shot-1250.png, shot-716.png.
    [switch]$Keep,
    # Print every check, not only the failures and the INFO lines.
    [switch]$Full,
    # The msedge.exe to use instead of the one found.
    [string]$Edge
)
$ErrorActionPreference = 'Stop'
$clock = [Diagnostics.Stopwatch]::StartNew()
$resultWait = 180 # seconds for test.js to finish: the chunk C timings run first

function Find-Edge {
    $candidates = [Collections.Generic.List[string]]::new()
    foreach ($root in ${env:ProgramFiles(x86)}, $env:ProgramFiles, $env:ProgramW6432) {
        if ($root) { $candidates.Add((Join-Path $root 'Microsoft\Edge\Application\msedge.exe')) }
    }
    foreach ($key in 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\App Paths\msedge.exe',
        'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\App Paths\msedge.exe',
        'HKCU:\SOFTWARE\Microsoft\Windows\CurrentVersion\App Paths\msedge.exe') {
        try {
            $value = (Get-ItemProperty -LiteralPath $key -ErrorAction Stop).'(default)'
            if ($value) { $candidates.Add($value.Trim('"')) }
        } catch {}
    }
    $candidates | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
}

function Remove-Folder([string]$path) {
    # Edge lets go of its profile's files a moment after it exits.
    for ($i = 0; $i -lt 20 -and (Test-Path -LiteralPath $path); $i++) {
        try { Remove-Item -LiteralPath $path -Recurse -Force } catch { Start-Sleep -Milliseconds 250 }
    }
    if (Test-Path -LiteralPath $path) { Write-Warning "could not remove $path" }
}

function Invoke-Cdp([string]$method, [hashtable]$params) {
    $id = ++$script:cdpId
    $bytes = [Text.Encoding]::UTF8.GetBytes((@{ id = $id; method = $method; params = $params } | ConvertTo-Json -Depth 6 -Compress))
    $cts = [Threading.CancellationTokenSource]::new([TimeSpan]::FromSeconds(30))
    try {
        [void]$script:ws.SendAsync([ArraySegment[byte]]::new($bytes), [Net.WebSockets.WebSocketMessageType]::Text, $true, $cts.Token).GetAwaiter().GetResult()
        while ($true) {
            # Whole messages before decoding: a UTF-8 character can span two reads.
            $message = [IO.MemoryStream]::new()
            do {
                $read = $script:ws.ReceiveAsync([ArraySegment[byte]]::new($script:buffer), $cts.Token).GetAwaiter().GetResult()
                if ($read.MessageType -eq [Net.WebSockets.WebSocketMessageType]::Close) { throw 'Edge closed the DevTools connection' }
                $message.Write($script:buffer, 0, $read.Count)
            } while (-not $read.EndOfMessage)
            $reply = [Text.Encoding]::UTF8.GetString($message.ToArray()) | ConvertFrom-Json
            if ($reply.id -eq $id) { break } # anything else is an event
        }
    } finally { $cts.Dispose() }
    if ($reply.error) { throw "DevTools $method failed: $($reply.error.message)" }
    $reply.result
}

# Several calls sent at once, then every answer read (in any order): a drag's moves, which Chromium
# hands to the page once a frame each when sent one by one (16 ms a move).
function Invoke-CdpBatch([object[]]$calls) {
    $ids = [Collections.Generic.HashSet[int]]::new()
    $cts = [Threading.CancellationTokenSource]::new([TimeSpan]::FromSeconds(30))
    try {
        foreach ($c in $calls) {
            $id = ++$script:cdpId
            [void]$ids.Add($id)
            $bytes = [Text.Encoding]::UTF8.GetBytes((@{ id = $id; method = $c.method; params = $c.params } | ConvertTo-Json -Depth 6 -Compress))
            [void]$script:ws.SendAsync([ArraySegment[byte]]::new($bytes), [Net.WebSockets.WebSocketMessageType]::Text, $true, $cts.Token).GetAwaiter().GetResult()
        }
        while ($ids.Count) {
            $message = [IO.MemoryStream]::new()
            do {
                $read = $script:ws.ReceiveAsync([ArraySegment[byte]]::new($script:buffer), $cts.Token).GetAwaiter().GetResult()
                if ($read.MessageType -eq [Net.WebSockets.WebSocketMessageType]::Close) { throw 'Edge closed the DevTools connection' }
                $message.Write($script:buffer, 0, $read.Count)
            } while (-not $read.EndOfMessage)
            $reply = [Text.Encoding]::UTF8.GetString($message.ToArray()) | ConvertFrom-Json
            if ($null -ne $reply.id -and $ids.Remove([int]$reply.id) -and $reply.error) { throw "DevTools $($c.method) failed: $($reply.error.message)" }
        }
    } finally { $cts.Dispose() }
}

function Invoke-Page([string]$expression) {
    (Invoke-Cdp 'Runtime.evaluate' @{ expression = $expression; returnByValue = $true }).result.value
}

function Seconds { '{0:0.0} s' -f $clock.Elapsed.TotalSeconds }

# A page call that returns a promise: its value once settled; what the page threw is an error here.
function Invoke-PageAwait([string]$expression) {
    $reply = Invoke-Cdp 'Runtime.evaluate' @{ expression = $expression; returnByValue = $true; awaitPromise = $true }
    if ($reply.exceptionDetails) {
        $what = if ($reply.exceptionDetails.exception) { $reply.exceptionDetails.exception.description } else { $reply.exceptionDetails.text }
        throw "the page threw: $what"
    }
    $reply.result.value
}

# The real-input pass's page calls: what the page threw is an error here.
function Invoke-PageOrThrow([string]$expression) {
    $reply = Invoke-Cdp 'Runtime.evaluate' @{ expression = $expression; returnByValue = $true }
    if ($reply.exceptionDetails) {
        $what = if ($reply.exceptionDetails.exception) { $reply.exceptionDetails.exception.description } else { $reply.exceptionDetails.text }
        throw "the page threw: $what"
    }
    $reply.result.value
}

# A real press as the mouse makes it, through Chromium's own input (hit testing, focus, click counts):
# moved there, then pressed and released (twice, with click counts 1 and 2, for a double-click), with
# Ctrl (2) or Shift (8) held. `$p`: { x, y, button (left, middle, right), mods, count, first } (first 2:
# only a double-click's second press).
function Send-Press($p) {
    $mask = @{ left = 1; right = 2; middle = 4 }[$p.button]
    $mods = 0
    if ($p.mods -contains 'ctrl') { $mods += 2 }
    if ($p.mods -contains 'shift') { $mods += 8 }
    [void](Invoke-Cdp 'Input.dispatchMouseEvent' @{ type = 'mouseMoved'; x = $p.x; y = $p.y; modifiers = $mods })
    if ($p.down) {
        # A press held (a drag's, SELECTION.md 3.12): released by a later step.
        [void](Invoke-Cdp 'Input.dispatchMouseEvent' @{ type = 'mousePressed'; x = $p.x; y = $p.y; button = $p.button; buttons = $mask; clickCount = 1; modifiers = $mods })
        return
    }
    $first = if ($p.first) { [int]$p.first } else { 1 }
    for ($k = $first; $k -le $p.count; $k++) {
        [void](Invoke-Cdp 'Input.dispatchMouseEvent' @{ type = 'mousePressed'; x = $p.x; y = $p.y; button = $p.button; buttons = $mask; clickCount = $k; modifiers = $mods })
        [void](Invoke-Cdp 'Input.dispatchMouseEvent' @{ type = 'mouseReleased'; x = $p.x; y = $p.y; button = $p.button; buttons = 0; clickCount = $k; modifiers = $mods })
    }
}

function Send-Move([double]$x, [double]$y) {
    [void](Invoke-Cdp 'Input.dispatchMouseEvent' @{ type = 'mouseMoved'; x = $x; y = $y })
}

# A drag's move with the left button held (SELECTION.md 3.12): from x0, y0 to x, y in steps of 4 px,
# as a hand moves the mouse, sent at once (Chromium hands the page the moves of a frame together, as
# for a quick hand). `$m`: test.js's selTest.step { x0, y0, x, y }.
function Send-DragMove($m) {
    $dx = [double]$m.x - [double]$m.x0
    $dy = [double]$m.y - [double]$m.y0
    $n = [Math]::Max(1, [int][Math]::Ceiling([Math]::Max([Math]::Abs($dx), [Math]::Abs($dy)) / 4))
    $calls = for ($k = 1; $k -le $n; $k++) {
        @{ method = 'Input.dispatchMouseEvent'; params = @{ type = 'mouseMoved'; x = [double]$m.x0 + $dx * $k / $n; y = [double]$m.y0 + $dy * $k / $n; button = 'left'; buttons = 1 } }
    }
    Invoke-CdpBatch @($calls)
}

# The drag's own auto-scroll (its timer) waited for until the list is at its end or top, 10 s at most.
function Wait-DragScroll([string]$until) {
    $limit = $clock.Elapsed.TotalSeconds + 10
    while (-not (Invoke-PageOrThrow "selTest.scrolled('$until')") -and $clock.Elapsed.TotalSeconds -lt $limit) { Start-Sleep -Milliseconds 30 }
}

# The left button released where the pointer is.
function Send-Release($m) {
    [void](Invoke-Cdp 'Input.dispatchMouseEvent' @{ type = 'mouseReleased'; x = $m.x; y = $m.y; button = 'left'; buttons = 0; clickCount = 1 })
}

# A real key as the keyboard makes it (Input.dispatchKeyEvent), to the focused element: keyDown with
# its text for a character (a letter, Space, Enter), else rawKeyDown; then keyUp; with Ctrl (2) or
# Shift (8) held, `count` times. `$k`: { key, code, vk, text, mods, count } (test.js's selTest.step).
function Send-KeyPress($k) {
    $mods = 0
    if ($k.mods -contains 'ctrl') { $mods += 2 }
    if ($k.mods -contains 'meta') { $mods += 4 }
    if ($k.mods -contains 'shift') { $mods += 8 }
    for ($n = 0; $n -lt $k.count; $n++) {
        $down = @{ type = 'rawKeyDown'; key = $k.key; code = $k.code; windowsVirtualKeyCode = $k.vk; nativeVirtualKeyCode = $k.vk; modifiers = $mods }
        if ($k.text) {
            $down.type = 'keyDown'
            $down.text = $k.text
            $down.unmodifiedText = $k.text
        }
        [void](Invoke-Cdp 'Input.dispatchKeyEvent' $down)
        [void](Invoke-Cdp 'Input.dispatchKeyEvent' @{ type = 'keyUp'; key = $k.key; code = $k.code; windowsVirtualKeyCode = $k.vk; nativeVirtualKeyCode = $k.vk; modifiers = $mods })
    }
}

# One row of the selection table set up by selTest, then each of its steps worked out when its turn
# comes (a footer button shows only after the step before it) and sent: a press or a key; a change
# of the list (words typed, a folder come from the server) is the page's own call.
function Invoke-SelCase([string]$id) {
    $steps = [int](Invoke-PageOrThrow "selTest.setup('$id')")
    for ($k = 0; $k -lt $steps; $k++) {
        $s = Invoke-PageOrThrow "JSON.stringify(selTest.step('$id', $k))" | ConvertFrom-Json
        if ($s.change) { [void](Invoke-PageOrThrow "selTest.change('$id', $k)") }
        elseif ($s.vk) { Send-KeyPress $s }
        elseif ($s.move) { Send-DragMove $s }
        elseif ($s.scroll) { Wait-DragScroll $s.scroll }
        elseif ($s.up) { Send-Release $s }
        else { Send-Press $s }
    }
}

# Browse's and the Downloads table's selection with real input (SELECTION.md 3.16, 3.11), once
# test.js is done: every row of selection-cases.json set up by test.js's selTest, pressed with
# Input.dispatchMouseEvent at the same named points and keyed with Input.dispatchKeyEvent, and read
# back; then the hover look and the keys after Select all's strip. Returns PASS/FAIL lines for the
# summary.
function Invoke-RealPass {
    $lines = [Collections.Generic.List[string]]::new()
    $ids = Invoke-PageOrThrow '(() => window.selTest ? JSON.stringify(selTest.ids()) : "")()'
    if (-not $ids) {
        $lines.Add('FAIL selection real input: test.js left no selTest')
        return $lines
    }
    # The keys reach the page as when its window is in front (a headless page has no focus of its own).
    [void](Invoke-Cdp 'Emulation.setFocusEmulationEnabled' @{ enabled = $true })
    $room = Invoke-PageOrThrow 'selTest.prepare()'
    $ids = @($ids | ConvertFrom-Json)
    foreach ($id in $ids) {
        try {
            Invoke-SelCase $id
            $lines.Add((Invoke-PageOrThrow "selTest.verdict('$id', 'real input')"))
        } catch {
            $lines.Add("FAIL selection real input: ${id}: $_")
        }
    }
    # The keyboard's place (the cursor row's bar and frame) only while the keys are in use, in Browse
    # and the Downloads table: real presses hide it, real keys (an arrow, a Tab into the list, a key in
    # the search box) show it; Ctrl or Shift held for a click (repeated as Windows repeats them) and
    # Esc don't. test.js's MARKS steps, each read after it is sent.
    foreach ($seq in 'browse', 'downloads', 'opened') {
        try {
            $steps = [int](Invoke-PageOrThrow "selTest.marksSetup('$seq')")
            for ($k = 0; $k -lt $steps; $k++) {
                $s = Invoke-PageOrThrow "JSON.stringify(selTest.marksStep('$seq', $k))" | ConvertFrom-Json
                if ($s.vk) { Send-KeyPress $s } else { Send-Press $s }
                [void](Invoke-PageOrThrow "selTest.marksRead('$seq', $k)")
            }
            $lines.Add((Invoke-PageOrThrow "selTest.marksVerdict('$seq', 'real input')"))
        } catch {
            $lines.Add("FAIL selection real input: the keyboard's place ($seq): $_")
        }
    }
    $point = { param($json) $xy = Invoke-PageOrThrow "JSON.stringify(selTest.point($json))" | ConvertFrom-Json; Send-Move $xy[0] $xy[1] }
    $outline = { param($i) Invoke-PageOrThrow "selTest.outline($i)" }
    # Every row box's look (selTest.rings): ticking, the rows and strips under the pointer, boxes drawn,
    # the boxes with an outline.
    $rings = { Invoke-PageOrThrow 'JSON.stringify(selTest.rings())' }
    try {
        # The hover look (3.7): while ticking no box has an outline or a ring, the pointer on a row's
        # name or on its strip (the user's choice, 2026-12-10); Select all's strip rings its box.
        [void](Invoke-PageOrThrow "selTest.setup('M1')")
        & $point "{ row: 7, at: 'name' }"
        $got = @(& $rings)
        & $point "{ row: 7, at: 'box+2x' }"
        $got += & $rings
        & $point "{ at: 'header-strip' }"
        $got += & $outline -1
        Send-Move 1 1
        $want = @('[true,[7],[],true,[]]', '[true,[7],[7],true,[]]', 'solid 2px')
        $name = 'selection real input: while ticking no box has an outline or a ring, the pointer on a row''s name or on its strip; Select all''s strip rings its box'
        $lines.Add($(if (($got -join '|') -eq ($want -join '|')) { "PASS $name" } else { "FAIL ${name}: got $($got -join ' | '), want $($want -join ' | ')" }))
        # In Explorer's state the strip under the pointer rings its box (2 px) and no other; a name
        # rings none; Select all's strip rings its box.
        [void](Invoke-PageOrThrow "selTest.setup('M8')")
        & $point "{ row: 6, at: 'name' }"
        $got = @(& $rings)
        & $point "{ row: 6, at: 'box+2x' }"
        $got += & $rings
        & $point "{ at: 'header-strip' }"
        $got += & $outline -1
        Send-Move 1 1
        $want = @('[false,[6],[],true,[]]', '[false,[6],[6],true,["6: solid 2px"]]', 'solid 2px')
        $name = 'selection real input: in Explorer''s state the strip under the pointer rings its box (2 px) and no other, a name none, Select all''s strip its box'
        $lines.Add($(if (($got -join '|') -eq ($want -join '|')) { "PASS $name" } else { "FAIL ${name}: got $($got -join ' | '), want $($want -join ' | ')" }))
        # 3.15 item 2: after a press on Select all's strip the Down arrow moves in the list (the focus
        # was left on the box before).
        [void](Invoke-PageOrThrow "selTest.setup('M32')")
        Send-Press (Invoke-PageOrThrow "JSON.stringify(selTest.step('M32', 0))" | ConvertFrom-Json)
        foreach ($type in 'rawKeyDown', 'keyUp') {
            [void](Invoke-Cdp 'Input.dispatchKeyEvent' @{ type = $type; key = 'ArrowDown'; code = 'ArrowDown'; windowsVirtualKeyCode = 40; nativeVirtualKeyCode = 40 })
        }
        $cursor = Invoke-PageOrThrow 'selTest.cursor()'
        $name = 'selection real input: after a press on Select all''s strip, the Down arrow moves the cursor in the list'
        $lines.Add($(if ($cursor -eq 1) { "PASS $name" } else { "FAIL ${name}: got cursor $cursor, want 1" }))
    } catch {
        $lines.Add("FAIL selection real input: the hover look and the keys: $_")
    }
    # A real drag (3.12): the list holds the pointer while it goes, so the drag goes on above the window
    # and ends with the release there, the pointer let go; no browser drag started in the whole pass,
    # no text selected, the drop overlay never shown.
    try {
        [void](Invoke-PageOrThrow "selTest.setup('G1')")
        Send-Press (Invoke-PageOrThrow "JSON.stringify(selTest.step('G1', 0))" | ConvertFrom-Json)
        $mv = Invoke-PageOrThrow "JSON.stringify(selTest.step('G1', 1))" | ConvertFrom-Json
        Send-DragMove $mv
        $held = Invoke-PageOrThrow 'selTest.captured()'
        Send-DragMove @{ x0 = $mv.x; y0 = $mv.y; x = $mv.x; y = -40 }
        Send-Release @{ x = $mv.x; y = -40 }
        $got = "$held $(Invoke-PageOrThrow 'selTest.afterDrag()')"
        $want = 'True [[0,1,2],false,false,0,"",true]'
        $name = 'selection real input: a drag holds the pointer on the list, goes on above the window and ends with the release there, the pointer let go; no browser drag, no text selected, no drop overlay'
        $lines.Add($(if ($got -eq $want) { "PASS $name" } else { "FAIL ${name}: got $got, want $want" }))
    } catch {
        $lines.Add("FAIL selection real input: the drag outside the window: $_")
    }
    try {
        foreach ($line in Invoke-AxCheck) { $lines.Add($line) }
    } catch {
        $lines.Add("FAIL selection accessibility tree: $_")
    }
    # The footer at 744 px (a 760 DIP window) with picks hidden: below 900 px Save to and the list's
    # note give way, so Download and its count stay inside (the live check found them pushed out).
    try {
        [void](Invoke-Cdp 'Emulation.setDeviceMetricsOverride' @{ width = 744; height = 700; deviceScaleFactor = 1; mobile = $false })
        try {
            $got = Invoke-PageOrThrow 'selTest.narrowFooter()'
        } finally {
            [void](Invoke-Cdp 'Emulation.clearDeviceMetricsOverride' @{})
        }
        $want = "[true,true,`"Download 2`",`" $([char]0xB7) 2 more hidden`",true]" # the dot: this file stays ASCII
        $lines.Add($(if ($got -eq $want) { 'PASS selection footer at 744 px: picks hidden, Download and its count inside, the hidden picks'' words whole' }
            else { "FAIL selection footer at 744 px: picks hidden, Download and its count inside, the hidden picks words whole: got $got, want $want" }))
    } catch {
        $lines.Add("FAIL selection footer at 744 px: $_")
    }
    foreach ($line in Invoke-FooterCuts) { $lines.Add($line) }
    $lines.Add("INFO selection real input: $($ids.Count) rows and 6 more with Input.dispatchMouseEvent and Input.dispatchKeyEvent, the list $room px tall")
    return $lines
}

# Settings > Transfers' countdown box (Countdown before grab acts, gui.json's queueEndCountdown) with
# real input, once test.js is done: a real click in the box, Ctrl+A and each character typed as its
# key, Enter; a real click on the panel's title to leave the box; Esc; Find a setting typed and
# Enter. test.js's cdTest sets it up (60 held), answers as the host and reads it back. PASS/FAIL lines.
function Invoke-CountdownSetting {
    $out = [Collections.Generic.List[string]]::new()
    if (-not (Invoke-PageOrThrow '(() => !!window.cdTest)()')) {
        $out.Add('FAIL countdown setting real input: test.js left no cdTest')
        return $out
    }
    [void](Invoke-Cdp 'Emulation.setFocusEmulationEnabled' @{ enabled = $true })
    $click = { param($xy) Send-Press @{ x = $xy[0]; y = $xy[1]; button = 'left'; mods = @(); count = 1 } }
    $key = {
        param([string]$name)
        $k = @{ Enter = @('Enter', 13, "`r"); Escape = @('Escape', 27, '') }[$name]
        Send-KeyPress @{ key = $k[0]; code = $k[0]; vk = $k[1]; text = $k[2]; mods = @(); count = 1 }
    }
    # What the box holds selected (Ctrl+A), then each character typed as its key: a digit or a letter.
    $type = {
        param([string]$text)
        Send-KeyPress @{ key = 'a'; code = 'KeyA'; vk = 65; text = ''; mods = @('ctrl'); count = 1 }
        foreach ($ch in $text.ToCharArray()) {
            $s = [string]$ch
            $u = $s.ToUpperInvariant()
            $code = if ($s -match '^\d$') { "Digit$s" } else { "Key$u" }
            Send-KeyPress @{ key = $s; code = $code; vk = [int][char]$u; text = $s; mods = @(); count = 1 }
        }
    }
    $verdict = { param([string]$name, [string]$want) $out.Add((Invoke-PageOrThrow "cdTest.verdict('$name', $want)")) }
    $why = "'Type a whole number of seconds from 10 to 300 (5 minutes).'"
    try {
        $at = Invoke-PageOrThrow 'JSON.stringify(cdTest.setup())' | ConvertFrom-Json
        & $click $at.box
        & $type '5'
        & $key 'Enter'
        & $verdict '5 and Enter: refused, why under the box, nothing sent, 60 kept' "{ value: '60', why: $why, sent: [], focus: 'queue-end-countdown' }"
        & $type '301'
        & $key 'Enter'
        & $verdict '301 and Enter: refused the same way' "{ value: '60', why: $why, sent: [] }"
        & $type '3600'
        & $key 'Enter'
        & $verdict '3600 (the most before the 5-minute cap) and Enter: refused too' "{ value: '60', why: $why, sent: [] }"
        & $type '12'
        & $click $at.away
        & $verdict '12 and a click on the panel title: set (setSetting queueEndCountdown 12)' "{ value: '12', why: '', sent: [['queueEndCountdown', 12]] }"
        [void](Invoke-PageOrThrow 'cdTest.answer(12)')
        & $click $at.box
        & $type '30'
        & $key 'Escape'
        & $verdict '30 and Esc: 12 back in the box, nothing sent, Settings open' "{ value: '12', why: '', sent: [], focus: 'queue-end-countdown', open: true, page: 'transfers' }"
        & $click $at.away
        & $verdict 'a click elsewhere after Esc sends nothing' "{ value: '12', sent: [] }"
        & $click $at.box
        & $type '300'
        & $key 'Enter'
        & $verdict '300 (5 minutes, the most) and Enter: set' "{ value: '300', why: '', sent: [['queueEndCountdown', 300]], focus: 'queue-end-countdown' }"
        [void](Invoke-PageOrThrow 'cdTest.answer(300)')
        & $click $at.box
        & $type '45'
        & $key 'Enter'
        & $verdict '45 and Enter: set' "{ value: '45', why: '', sent: [['queueEndCountdown', 45]], focus: 'queue-end-countdown' }"
        [void](Invoke-PageOrThrow 'cdTest.answer(45)')
        & $click $at.find
        & $type 'countdown'
        & $verdict 'Find a setting: countdown typed lists it, then Keep the PC awake' "{ found: ['Transfers $([char]0x203A) Countdown before grab acts', 'Transfers $([char]0x203A) Keep the PC awake'] }"
        & $key 'Enter'
        & $verdict 'Find a setting: Enter opens Transfers with the focus in the box' "{ page: 'transfers', focus: 'queue-end-countdown', value: '45' }"
    } catch {
        $out.Add("FAIL countdown setting real input: $_")
    } finally {
        try { [void](Invoke-PageOrThrow 'cdTest.end()') } catch { $out.Add("FAIL countdown setting real input: the page put back: $_") }
    }
    return $out
}

# The server form's Save after a refused login (ADD-SERVER.md 5.5, 5.7) with real input, once test.js is done:
# passwords typed into the box (umlauts, Georgian, quotes, emoji, a space at each end), Enter in a field, Enter held
# down, clicks and double-clicks on Try again and Save anyway. test.js's formTest answers as the host. PASS/FAIL lines.
function Invoke-FormPass {
    $out = [Collections.Generic.List[string]]::new()
    if (-not (Invoke-PageOrThrow '(() => !!window.formTest)()')) {
        $out.Add('FAIL server form real input: test.js left no formTest')
        return $out
    }
    [void](Invoke-Cdp 'Emulation.setFocusEmulationEnabled' @{ enabled = $true })
    $click = {
        param([string]$sel, [int]$count = 1)
        $xy = Invoke-PageOrThrow "JSON.stringify(formTest.at('$sel'))" | ConvertFrom-Json
        Send-Press @{ x = $xy[0]; y = $xy[1]; button = 'left'; mods = @(); count = $count }
    }
    $type = { param([string]$sel, [string]$text) & $click $sel 3; [void](Invoke-Cdp 'Input.insertText' @{ text = $text }) }
    $enter = { Send-KeyPress @{ key = 'Enter'; code = 'Enter'; vk = 13; text = "`r"; mods = @(); count = 1 } }
    $space = { Send-KeyPress @{ key = ' '; code = 'Space'; vk = 32; text = ' '; mods = @(); count = 1 } }
    $refuse = { [void](Invoke-PageOrThrow 'formTest.refuse(0)') }
    $verdict = {
        param([string]$name, [string]$want)
        $got = (Invoke-PageOrThrow 'formTest.take()') | ConvertTo-Json # as a string of the page's
        $out.Add((Invoke-PageOrThrow "formTest.verdict('$name', $got, $want)"))
    }
    $again = "['Try again', true]"
    try {
        [void](Invoke-PageOrThrow 'formTest.open()')
        & $type '#f-name' 'box'
        & $type '#f-host' 'box.example'
        & $type '#f-user' 'tester'
        $umlauts = "Gr$([char]0xFC)$([char]0xDF)e"
        $georgian = "$([char]0x10E2)$([char]0x10D4)$([char]0x10E1)$([char]0x10E2)$([char]0x10D8)"
        $emoji = [char]::ConvertFromUtf32(0x1F511)
        foreach ($pw in $umlauts, $georgian, 'a"b''c\d <e> & %F%', $emoji, ' at both ends ') {
            & $type '#f-secret' $pw
            & $enter
            $js = $pw | ConvertTo-Json
            & $verdict "a password of $($pw.Length) characters typed and Enter: one Save with it" "{ sent: [['serverSave', false, $js, 'box.example']], typed: $js }"
            & $refuse
        }
        $last = "' at both ends '"
        for ($i = 0; $i -lt 3; $i++) { & $enter }
        & $verdict 'Enter after the refusal, three times: nothing sent, the refusal still under the password' "{ sent: [], focus: 'f-secret', says: ['secret'], save: $again, typed: $last }"
        & $click '#f-name'
        for ($i = 0; $i -lt 12; $i++) {
            [void](Invoke-Cdp 'Input.dispatchKeyEvent' @{ type = 'keyDown'; key = 'Enter'; code = 'Enter'; windowsVirtualKeyCode = 13; nativeVirtualKeyCode = 13; text = "`r"; unmodifiedText = "`r"; autoRepeat = ($i -gt 0) })
        }
        [void](Invoke-Cdp 'Input.dispatchKeyEvent' @{ type = 'keyUp'; key = 'Enter'; code = 'Enter'; windowsVirtualKeyCode = 13; nativeVirtualKeyCode = 13 })
        & $verdict 'Enter held down after the refusal: nothing sent' "{ sent: [], says: ['secret'], save: $again }"
        & $click '#form-save'
        & $verdict 'a click on Try again: one login' "{ sent: [['serverSave', true, $last, 'box.example']], typed: $last }"
        & $refuse
        # A double-click, the refusal back before its second press: as from a server beside this PC.
        [void](Invoke-PageOrThrow 'formTest.refuseEach(0)')
        & $click '#form-save' 2
        & $verdict 'a double-click on Try again, refused in between: one login' "{ sent: [['serverSave', true, $last, 'box.example']], save: $again }"
        & $type '#f-secret' 'other'
        & $click '#form-save' 2
        & $verdict 'a double-click on Save, refused in between: one login' "{ sent: [['serverSave', false, 'other', 'box.example']], save: $again }"
        [void](Invoke-PageOrThrow 'delete sent.push')
        [void](Invoke-PageOrThrow "document.querySelector('#form-save').focus()")
        & $enter
        & $verdict 'Enter on Try again itself: nothing sent' "{ sent: [], says: ['secret'], save: $again }"
        [void](Invoke-PageOrThrow "document.querySelector('#form-save').focus()")
        & $space
        & $verdict 'Space on Try again: one login' "{ sent: [['serverSave', true, 'other', 'box.example']] }"
        & $refuse
        & $type '#f-host' 'other.example'
        & $verdict 'another host typed: Save anyway is gone, Save is Save' "{ save: ['Save', false], typed: 'other' }"
        & $type '#f-host' 'box.example'
        & $click '#form-anyway' 2
        & $verdict 'typed back, a double-click on Save anyway: one' "{ sent: [['serverSaveAnyway', false, 'other', 'box.example']] }"
    } catch {
        $out.Add("FAIL server form real input: $_")
    } finally {
        try { [void](Invoke-PageOrThrow 'formTest.end()') } catch { $out.Add("FAIL server form real input: the page put back: $_") }
    }
    return $out
}

# Browse's list in the accessibility tree Edge builds (SELECTION.md 3.13), read over DevTools as a
# screen reader gets it: a grid named "Files", multiselectable, the cursor row its active
# descendant, the ticked rows "selected" (a new list's first row, nothing picked, not); the live region a polite
# status saying the picks; an empty folder's words the grid's description. PASS/FAIL lines.
function Invoke-AxCheck {
    $out = [Collections.Generic.List[string]]::new()
    $object = { param($id) (Invoke-Cdp 'Runtime.evaluate' @{ expression = "document.getElementById('$id')" }).result.objectId }
    $node = { param($id) (Invoke-Cdp 'Accessibility.getPartialAXTree' @{ objectId = (& $object $id); fetchRelatives = $false }).nodes[0] }
    $prop = { param($n, $name) ($n.properties | Where-Object { $_.name -eq $name } | Select-Object -First 1).value }
    $report = {
        param($name, $got, $want)
        $g = $got | ConvertTo-Json -Compress -Depth 5
        $w = $want | ConvertTo-Json -Compress -Depth 5
        $out.Add($(if ($g -eq $w) { "PASS selection accessibility tree: $name" } else { "FAIL selection accessibility tree: ${name}: got $g, want $w" }))
    }
    [void](Invoke-Cdp 'Accessibility.enable' @{})
    try {
        # Rows 1, 3 and 5 ticked, the cursor on 5.
        [void](Invoke-PageOrThrow "selTest.setup('M1')")
        $grid = & $node 'results'
        $active = & $prop $grid 'activedescendant'
        $rows = @((Invoke-Cdp 'Accessibility.queryAXTree' @{ objectId = (& $object 'results'); role = 'row' }).nodes)
        $selected = @($rows | ForEach-Object { [bool](& $prop $_ 'selected').value })
        & $report 'the list is a grid named Files, multiselectable, the cursor row its active descendant; its rows selected as ticked' `
            @($grid.role.value, $grid.name.value, [bool](& $prop $grid 'multiselectable').value, @($active.relatedNodes)[0].idref, $selected) `
            @('grid', 'Files', $true, 'res-r5', @($false, $true, $false, $true, $false, $true, $false, $false, $false, $false))
        # A new list: nothing picked; its first row the active descendant, not selected.
        [void](Invoke-PageOrThrow "selTest.setup('M7')")
        $grid = & $node 'results'
        $active = & $prop $grid 'activedescendant'
        $rows = @((Invoke-Cdp 'Accessibility.queryAXTree' @{ objectId = (& $object 'results'); role = 'row' }).nodes)
        & $report 'a new list''s first row (the cursor''s, nothing picked) is the active descendant, not selected' `
            @(@($active.relatedNodes)[0].idref, [bool](& $prop $rows[0] 'selected').value) @('res-r0', $false)
        # The live region after a tick: a polite status with the words.
        [void](Invoke-PageOrThrow "selTest.setup('M10')")
        Send-Press (Invoke-PageOrThrow "JSON.stringify(selTest.step('M10', 0))" | ConvertFrom-Json)
        $words = Invoke-PageOrThrow 'selTest.say()'
        $status = & $node 'sel-said'
        $text = @((Invoke-Cdp 'Accessibility.queryAXTree' @{ objectId = (& $object 'sel-said'); role = 'StaticText' }).nodes | ForEach-Object { $_.name.value }) -join ''
        & $report 'the live region is a polite status; after a tick it says how ticking works and the count' `
            @($status.role.value, (& $prop $status 'live').value, $text) `
            @('status', 'polite', 'Selecting several: a click or Ctrl+Space adds or removes a row. Esc unselects all. 1 selected.')
        if ($words -ne $text) { $out.Add("FAIL selection accessibility tree: the live region's words in the tree: got $text, the page has $words") }
        # An empty folder: its words describe the grid.
        [void](Invoke-PageOrThrow 'selTest.empty()')
        $grid = & $node 'results'
        & $report 'an empty folder''s words are the grid''s description' @($grid.description.value) @('This folder is empty.')
    } finally {
        [void](Invoke-Cdp 'Accessibility.disable' @{})
    }
    return $out
}

# The footer's texts cut short with an ellipsis (what Cut or Copy holds, #summary's note, the rows' or
# results' source, " - 2 more hidden", the Undo line's words): one cut to a letter or two reads as garbage (the chunk 3
# lander saw a lone "l..." of "listed from the server 2 min ago" at 744 px with 5 ticked), so each
# shows whole, cut with 40 px or more of it, or not at all, in every state test.js's selTest.footerScan
# sets, at 1300 down to 700 px (both sides of the 900 px rules; just above them the footer is
# fullest), light and dark. And in each (selTest.footerFit): Download with its count and Choose... stay
# inside the footer, the count's tag and Clear whole, the Undo line's words whole from 744 px (the
# window's least width; but for "All 1,300 selected" at 760 px and less), the give-way steps taken
# only where something didn't fit, none from 1100 px (but with an activity, picks hidden and the Undo
# line at 1100 px), " - 2 more hidden" never cut to a fragment while they are off, an activity's bar
# never over the Undo line from 899 px (the footer fragment fix's run saw Download pushed out at 901 px
# in search results with picks hidden and at 744 px with 1,232 ticked, and the line's words cut
# between 901 and 1000 px, where the 900 px rules were off; its review saw the bar over the line's
# words at 901 to 1015 px and " - 2 more hidden" gone at 972 to 1012 px). Then: in a wide window Refresh
# stays beside the Undo line, below 900 px in search results it steps aside so the line keeps its
# words, but stays with picks hidden; a note with room enough still shows cut with its ellipsis; the
# footer widened and narrowed again (its ResizeObserver) brings the source and Save to's label back
# and takes them away. PASS/FAIL lines.
function Invoke-FooterCuts {
    $out = [Collections.Generic.List[string]]::new()
    $width = { param($w) [void](Invoke-Cdp 'Emulation.setDeviceMetricsOverride' @{ width = $w; height = 700; deviceScaleFactor = 1; mobile = $false }) }
    $theme = { param($t) [void](Invoke-Cdp 'Emulation.setEmulatedMedia' @{ features = @(@{ name = 'prefers-color-scheme'; value = $t }) }) }
    $look = { param($state, $kind) Invoke-PageAwait "selTest.footerLook('$state', '$kind')" | ConvertFrom-Json }
    $report = {
        param($name, $got, $want)
        $g = ConvertTo-Json -InputObject $got -Compress -Depth 5
        $w = ConvertTo-Json -InputObject $want -Compress -Depth 5
        $out.Add($(if ($g -eq $w) { "PASS selection footer: $name" } else { "FAIL selection footer: ${name}: got $g, want $w" }))
    }
    # The texts cut to a fragment in every state at that width, light and dark.
    $scan = {
        param($w)
        & $width $w
        $frags = @()
        foreach ($t in 'light', 'dark') {
            & $theme $t
            $frags += @(Invoke-PageAwait 'selTest.footerScan()' | ConvertFrom-Json | ForEach-Object { "$t $_" })
        }
        & $theme 'light'
        return , $frags
    }
    # The footer's room in every state at that width, light and dark: what must stay whole and doesn't,
    # the states whose Undo line's words aren't whole, the states that took the give-way steps.
    $fit = {
        param($w)
        & $width $w
        $r = [ordered]@{ bad = @(); cut = @(); steps = @(); over = @() }
        foreach ($t in 'light', 'dark') {
            & $theme $t
            $f = Invoke-PageAwait 'selTest.footerFit()' | ConvertFrom-Json
            foreach ($k in 'bad', 'cut', 'steps', 'over') { $r[$k] += @($f.$k | ForEach-Object { "$t $_" }) }
        }
        & $theme 'light'
        return $r
    }
    $states = '40 states: a folder and search results, a long note, nothing picked, 1, 5 ticked, 2 of them hidden, the Undo line, 1,232 ticked, 2 rows copied; light and dark'
    $fitStates = '52 states: those 40 and an activity running with the Undo line (with picks hidden, with All 1,300 selected); light and dark'
    try {
        foreach ($w in 1300, 1100, 1000, 960, 950, 920, 901, 900, 899, 760, 744, 700) {
            try {
                & $report "at $w px each text it cuts short shows 40 px or more of itself or nothing ($states)" (& $scan $w) @()
            } catch { $out.Add("FAIL selection footer: at $w px: $_") }
        }
        foreach ($w in 1300, 1264, 1100, 1000, 960, 950, 920, 901, 900, 899, 760, 744, 700) {
            try {
                $f = & $fit $w
                & $report "at $w px Download with its count and Choose... stay inside the footer, the count's tag and Clear whole, the give-way steps taken only where something didn't fit, ' - 2 more hidden' never a fragment while they are off ($fitStates)" $f.bad @()
                # At 760 px and less the 900 px rules have taken every step already: "All 1,300 selected"
                # beside the tag "1,300 selected (8.8 GiB+)" has no more room and is cut with its ellipsis.
                if ($w -ge 744) {
                    $want = @(if ($w -le 760) { foreach ($t in 'light', 'dark') { foreach ($k in 'folder', 'results') { foreach ($l in '', ' long') { foreach ($u in 'big-undo', 'big-undo+busy') { "$t $k $u$l" } } } } })
                    & $report "at $w px the Undo line's words show whole in the 28 states with the line$(if ($w -le 760) { ' but All 1,300 selected' }) (the give-way steps make room)" $f.cut $want
                }
                # With an activity running, picks hidden and the Undo line, " - 2 more hidden" would be
                # cut to a fragment at 1100 px (15 to 28 px): Save to gives way there too.
                if ($w -ge 1100) {
                    $want = @(if ($w -eq 1100) { foreach ($t in 'light', 'dark') { foreach ($k in 'folder', 'results') { "$t $k undo-all-hidden+busy"; "$t $k undo-all-hidden+busy long" } } })
                    & $report "at $w px nothing gives way: Save to keeps its label and its wide field$(if ($w -eq 1100) { ' but with an activity, picks hidden and the Undo line' }) ($fitStates)" $f.steps $want
                }
                # The activity's bar never drawn over the Undo line from 899 px (below, every step is
                # taken and there is no room left for both).
                if ($w -ge 899) { & $report "at $w px an activity's bar stays clear of the Undo line (12 states with both, light and dark)" $f.over @() }
            } catch { $out.Add("FAIL selection footer: the room at $w px: $_") }
        }
        # A wide window: no fragment either, and nothing of the narrow window's rules (Refresh stays).
        $frags = & $scan 1264
        $l = & $look 'undo-all' 'results'
        & $report "at 1264 px no text is cut to under 40 px ($states); in search results the source and Refresh stay beside the Undo line, all whole" `
            @($frags, $l.'list-status', $l.refresh, $l.'ops-text') @(@(), 'whole', $true, 'whole')
        # A source already cut to nothing stays in place (no fragment there): nothing moves.
        & $width 1000
        $l = & $look 'undo-all' 'folder'
        & $report 'at 1000 px in a folder with the Undo line nothing steps aside (the source, cut to nothing, keeps its place)' @($l.'browse-status', $l.'ops-text', $l.stepped) @('away', 'whole', @())
        & $width 899
        $l = & $look 'five-hidden' 'results'
        & $report 'at 899 px in search results with 2 picks hidden (no Undo line) Refresh stays and the source is whole' @($l.refresh, $l.'list-status') @($true, 'whole')
        & $width 744
        $l = & $look 'undo-all' 'results'
        & $report 'at 744 px in search results the Undo line keeps its words with its dot (Refresh steps aside below 900 px), Download inside' @($l.'ops-text', $l.dot, $l.refresh, $l.inside) @('whole', $true, $false, $true)
        $l = & $look 'five' 'folder'
        & $report 'at 744 px with 5 ticked the list''s note, with room enough, shows cut with its ellipsis; the source not at all' @($l.'summary-note', $l.'browse-status', $l.stepped) @('cut', 'away', @())
        $got = @((& $look 'undo-all' 'folder').'browse-status')
        & $width 1264
        $got += (Invoke-PageAwait "selTest.footerLook('')" | ConvertFrom-Json).'browse-status'
        & $width 744
        $got += (Invoke-PageAwait "selTest.footerLook('')" | ConvertFrom-Json).'browse-status'
        & $report 'the source stepped aside at 744 px (the Undo line showing) comes back whole in a window 1264 px wide and goes again at 744 px' $got @('away', 'whole', 'away')
        # Save to's room follows the window's width too: given at 960 px in search results with the Undo
        # line (Save to's alone: Refresh stays), taken back at 1264 px, given again at 960 px.
        & $width 960
        $l = & $look 'undo-all' 'results'
        $got = @(, @($l.label, $l.'ops-text', $l.refresh))
        & $width 1264
        $l = Invoke-PageAwait "selTest.footerLook('')" | ConvertFrom-Json
        $got += , @($l.label, $l.'ops-text', $l.refresh)
        & $width 960
        $l = Invoke-PageAwait "selTest.footerLook('')" | ConvertFrom-Json
        $got += , @($l.label, $l.'ops-text', $l.refresh)
        & $report 'in search results with the Undo line Save to''s label steps aside at 960 px (the line whole, Refresh staying), comes back in a window 1264 px wide and goes again at 960 px' `
            $got @(@($false, 'whole', $true), @($true, 'whole', $true), @($false, 'whole', $true))
        # With a tag in Save to's field ("This time") its field narrows further, as below 900 px.
        [void](Invoke-PageOrThrow 'selTest.footerOnce()')
        $l = Invoke-PageAwait "selTest.footerLook('')" | ConvertFrom-Json
        [void](Invoke-PageOrThrow 'selTest.footerOnce(false)')
        & $report 'at 960 px in search results with the Undo line and This time in Save to, its field narrows to 130 px beside its whole tag, the line whole, Download inside' `
            @($l.field, $l.tag, $l.label, $l.'ops-text', $l.inside) @(130, $true, $false, 'whole', $true)
    } catch {
        $out.Add("FAIL selection footer: the cut texts: $_")
    } finally {
        [void](Invoke-Cdp 'Emulation.setEmulatedMedia' @{ features = @() })
        [void](Invoke-Cdp 'Emulation.clearDeviceMetricsOverride' @{})
        try { [void](Invoke-PageOrThrow 'selTest.footerEnd()') } catch { $out.Add("FAIL selection footer: the page put back: $_") }
    }
    return $out
}

$ui = [IO.Path]::GetFullPath([IO.Path]::Combine($PSScriptRoot, '..', '..', 'src', 'gui', 'ui'))
$edgeExe = if ($Edge) { $Edge } else { Find-Edge }
if (-not $edgeExe -or -not (Test-Path -LiteralPath $edgeExe -PathType Leaf)) {
    Write-Host 'page-logic: SKIPPED: Microsoft Edge (msedge.exe) not found; pass -Edge <path to msedge.exe> to name one'
    exit 77
}
$edgeVersion = (Get-Item -LiteralPath $edgeExe).VersionInfo.ProductVersion

$ownWork = -not $Work
$Work = if ($ownWork) {
    Join-Path ([IO.Path]::GetTempPath()) "grab-page-test-$([Guid]::NewGuid().ToString('N').Substring(0, 8))"
} else {
    $PSCmdlet.GetUnresolvedProviderPathFromPSPath($Work)
}
$keepWork = $Keep -or -not $ownWork
# A profile name of its own, so the clean-up below never touches another run's Edge.
$profileName = "edge-profile-$([Guid]::NewGuid().ToString('N').Substring(0, 8))"
$profileDir = Join-Path $Work $profileName
$proc = $null
$edgeOut = $null
$edgeErr = $null
$ws = $null
$buffer = [byte[]]::new(1MB)
$cdpId = 0
$code = 1
$summary = $null
try {
    # The page: everything in src/gui/ui, index.html with test.js after app.js and without the CSP
    # (its script-src 'self' does not cover a file:// page).
    $page = Join-Path $Work 'page'
    if (Test-Path -LiteralPath $page) { Remove-Item -LiteralPath $page -Recurse -Force }
    New-Item -ItemType Directory -Force $page | Out-Null
    Get-ChildItem -LiteralPath $ui | Copy-Item -Destination $page -Recurse
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'test.js') -Destination $page
    # The save-to rules' case table (tests/saveto-cases.json, which test_saveto.cpp reads too) as a
    # script that sets one global: a file:// page can't fetch a file (SAVETO.md 3.13). Browse's
    # selection table (selection-cases.json, SELECTION.md 3.16) the same way.
    $cases = [IO.File]::ReadAllText([IO.Path]::Combine($PSScriptRoot, '..', 'saveto-cases.json'))
    [IO.File]::WriteAllText((Join-Path $page 'saveto-cases.js'), "window.SAVETO_CASES = $cases;`n", [Text.UTF8Encoding]::new($false))
    $selection = [IO.File]::ReadAllText((Join-Path $PSScriptRoot 'selection-cases.json'))
    [IO.File]::WriteAllText((Join-Path $page 'selection-cases.js'), "window.SELECTION_CASES = $selection;`n", [Text.UTF8Encoding]::new($false))
    $html = [IO.File]::ReadAllText((Join-Path $ui 'index.html'))
    $html = $html -replace '<meta http-equiv="Content-Security-Policy"[^>]*>', ''
    $appTag = '<script src="app.js"></script>'
    if (-not $html.Contains($appTag)) { throw "src/gui/ui/index.html has no $appTag" }
    $html = $html.Replace($appTag, "$appTag`n<script src=`"saveto-cases.js`"></script>`n<script src=`"selection-cases.js`"></script>`n<script src=`"test.js`"></script>")
    [IO.File]::WriteAllText((Join-Path $page 'index.html'), $html, [Text.UTF8Encoding]::new($false))
    $url = ([Uri](Join-Path $page 'index.html')).AbsoluteUri

    # Port 0: Edge takes a free port and writes it to DevToolsActivePort in its profile.
    # Timers run at full rate even when Edge thinks the page is in the background: test.js waits on
    # timers and frames, and a throttled page can take minutes (one CI run, 2026-11-21, gave no result
    # in 180 s; the re-run passed in 21 s).
    $edgeArgs = @('--headless=new', '--disable-gpu', '--no-first-run', '--no-default-browser-check', '--disable-sync',
        '--disable-extensions', '--disable-background-networking', '--disable-component-update',
        '--disable-background-timer-throttling', '--disable-renderer-backgrounding', '--disable-backgrounding-occluded-windows',
        '--enable-logging=stderr', '--enable-precise-memory-info', '--remote-debugging-port=0', "--user-data-dir=$profileDir",
        '--window-size=1400,900', $url)
    $start = [Diagnostics.ProcessStartInfo]::new($edgeExe)
    foreach ($arg in $edgeArgs) { $start.ArgumentList.Add($arg) }
    $start.UseShellExecute = $false
    $start.RedirectStandardOutput = $true # both read to the end, so Edge never waits on a full pipe
    $start.RedirectStandardError = $true
    $proc = [Diagnostics.Process]::Start($start)
    $edgeOut = $proc.StandardOutput.ReadToEndAsync() # not shown
    $edgeErr = $proc.StandardError.ReadToEndAsync() # shown when the run fails
    $portFile = Join-Path $profileDir 'DevToolsActivePort'
    $port = 0
    $until = $clock.Elapsed.TotalSeconds + 60
    while (-not $port) {
        # An exit with 0 can be a hand-over (Edge swapping in a staged update relaunches itself).
        if ($proc.HasExited -and $proc.ExitCode -ne 0) { throw "Edge exited (code $($proc.ExitCode)) before it opened DevTools" }
        if ($clock.Elapsed.TotalSeconds -gt $until) { throw 'Edge did not open DevTools within 60 s' }
        Start-Sleep -Milliseconds 100
        try { [void][int]::TryParse((Get-Content -LiteralPath $portFile -TotalCount 1), [ref]$port) } catch {}
    }
    $target = $null
    while (-not $target) {
        if ($clock.Elapsed.TotalSeconds -gt $until) { throw "Edge on port $port shows no page target for $url" }
        try {
            $targets = Invoke-RestMethod -NoProxy -TimeoutSec 5 -Uri "http://127.0.0.1:$port/json/list" # one array, not enumerated
            $target = $targets | Where-Object { $_.type -eq 'page' -and $_.url -like '*/page/index.html' } | Select-Object -First 1
        } catch {}
        if (-not $target) { Start-Sleep -Milliseconds 100 }
    }

    $ws = [Net.WebSockets.ClientWebSocket]::new()
    $ws.Options.Proxy = $null # straight to 127.0.0.1, even with HTTP_PROXY set
    $connect = [Threading.CancellationTokenSource]::new([TimeSpan]::FromSeconds(30))
    try { [void]$ws.ConnectAsync([Uri]$target.webSocketDebuggerUrl, $connect.Token).GetAwaiter().GetResult() } finally { $connect.Dispose() }
    $result = $null
    $until = $clock.Elapsed.TotalSeconds + $resultWait
    while (-not $result -and $clock.Elapsed.TotalSeconds -lt $until) {
        $result = Invoke-Page '(() => { const e = document.getElementById("test-out"); return e ? e.textContent : null; })()'
        if (-not $result) { Start-Sleep -Milliseconds 200 }
    }

    if ($result -and $keepWork) {
        # Screenshots of the final state at two widths, for a look.
        try {
            foreach ($w in 1250, 716) {
                [void](Invoke-Page "(() => { const p = document.getElementById('downloads'); p.style.width = '${w}px'; updateDlStep(); renderDlBody(); return true; })()")
                Start-Sleep -Milliseconds 300
                $shot = (Invoke-Cdp 'Page.captureScreenshot' @{ format = 'png' }).data
                if ($shot) { [IO.File]::WriteAllBytes((Join-Path $Work "shot-$w.png"), [Convert]::FromBase64String($shot)) }
            }
        } catch { Write-Warning "no screenshots: $_" }
    }

    # Browse's selection with real input, in this Edge (SELECTION.md 3.16), then Settings' countdown box.
    $realLines = @()
    if ($result) {
        $realStart = $clock.Elapsed.TotalSeconds
        try { $realLines = @(Invoke-RealPass) } catch { $realLines = @("FAIL selection real input: $_") }
        try { $realLines += @(Invoke-CountdownSetting) } catch { $realLines += "FAIL countdown setting real input: $_" }
        try { $realLines += @(Invoke-FormPass) } catch { $realLines += "FAIL server form real input: $_" }
        $realLines += 'INFO selection real input: {0:0.0} s' -f ($clock.Elapsed.TotalSeconds - $realStart)
    }

    if (-not $result) {
        # Where it stopped: the checks done so far (test.js's own list) and how Edge sees the page.
        try {
            $where = Invoke-Page '(() => { const o = window.pageTestOut || []; return JSON.stringify({ checks: o.length, last: o.slice(-3), visibility: document.visibilityState, ready: document.readyState }); })()'
            if ($where) { Write-Host "page-logic: test.js had not finished: $where" }
        } catch { Write-Host "page-logic: the page did not answer: $_" }
        $summary = "FAILED: no result from test.js within $resultWait s (did app.js or test.js throw before it finished?)"
    } else {
        # test.js's lines, then the real-input pass's, counted together.
        $lines = @($result -split "`r?`n") + $realLines
        $passed = @($lines | Where-Object { $_ -like 'PASS *' }).Count
        $failed = @($lines | Where-Object { $_ -like 'FAIL *' }).Count
        $thrown = @($lines | Where-Object { $_ -like 'EXCEPTION *' }).Count
        # The first line is test.js's own verdict: ALL PASS (0) or FAILED (<count>).
        foreach ($line in $lines | Select-Object -Skip 1) {
            if ($Full -or $line -notlike 'PASS *') { Write-Host $line }
        }
        $total = $passed + $failed
        if ($lines[0] -eq 'ALL PASS (0)' -and $failed -eq 0 -and $thrown -eq 0 -and $passed -gt 0) {
            $summary = "all $total checks passed"
            $code = 0
        } else {
            $summary = "FAILED: $failed of $total checks failed" + $(if ($thrown) { ", test.js threw" } else { '' })
        }
    }
} catch {
    $summary = "FAILED: $_"
} finally {
    if ($ws) { $ws.Dispose() }
    if ($proc -and -not $proc.HasExited) { try { $proc.Kill($true) } catch {} }
    Get-CimInstance Win32_Process -Filter "Name='msedge.exe'" | Where-Object { $_.CommandLine -like "*$profileName*" } |
        ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
    if ($code -ne 0 -and $edgeErr -and $edgeErr.Wait(2000) -and $edgeErr.Result.Trim()) {
        Write-Host "Edge's stderr (last lines):"
        $edgeErr.Result.Trim() -split "`r?`n" | Select-Object -Last 20 | ForEach-Object { Write-Host "  $_" }
    }
    Remove-Folder $profileDir
    if ($keepWork) { Write-Host "page-logic: scratch folder kept: $Work" } else { Remove-Folder $Work }
}
Write-Host "page-logic: $summary (Edge $edgeVersion, $(Seconds))"
exit $code

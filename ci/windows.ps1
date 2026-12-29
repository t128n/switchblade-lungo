# Types into a real text box on Windows and checks what arrives. Also checks that text expansion survives
# Switchblade's job object, which kills what a command leaves behind.
param([Parameter(Mandatory)][string]$Program, [switch]$Inside)
$ErrorActionPreference = 'Stop'

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class Test {
    [StructLayout(LayoutKind.Sequential)] struct Limits {
        public long a, b; public uint Flags; public UIntPtr c, d; public uint e; public UIntPtr f; public uint g, h;
        public ulong i, j, k, l, m, n; public UIntPtr o, p, q, r;
    }
    [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr CreateJobObjectW(IntPtr sec, IntPtr name);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool SetInformationJobObject(IntPtr job, int kind, ref Limits l, int size);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool AssignProcessToJobObject(IntPtr job, IntPtr process);
    [DllImport("kernel32.dll")] static extern IntPtr GetCurrentProcess();
    [DllImport("user32.dll")] static extern void keybd_event(byte key, byte scan, uint flags, UIntPtr extra);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern short VkKeyScanW(char c);
    [DllImport("user32.dll")] static extern uint MapVirtualKeyW(uint code, uint kind);
    public static void EnterJob() {
        var l = new Limits { Flags = 0x2000 }; // JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
        IntPtr job = CreateJobObjectW(IntPtr.Zero, IntPtr.Zero);
        if (job == IntPtr.Zero || !SetInformationJobObject(job, 9, ref l, Marshal.SizeOf(l)) || !AssignProcessToJobObject(job, GetCurrentProcess()))
            throw new System.ComponentModel.Win32Exception();
    }
    static void Send(byte key, uint flags) { keybd_event(key, (byte)MapVirtualKeyW(key, 0), flags, UIntPtr.Zero); }
    public static void Tap(byte key) { Send(key, 0); Send(key, 2); }
    public static void Press(char c) {
        short key = VkKeyScanW(c);
        bool shift = (key & 0x100) != 0;
        if (shift) Send(0x10, 0);
        Send((byte)key, 0);
        Send((byte)key, 2);
        if (shift) Send(0x10, 2);
    }
}
'@

if ($Inside) {
    [Test]::EnterJob()
    & $Program on
    exit $LASTEXITCODE
}

$config = Join-Path $env:APPDATA 'switchblade-lungo\match'
New-Item -ItemType Directory -Force $config | Out-Null
Copy-Item (Join-Path $PSScriptRoot 'match.yml') (Join-Path $config 'base.yml')
pwsh -NoProfile -File $PSCommandPath -Program $Program -Inside
if ($LASTEXITCODE -ne 0) { throw 'text expansion did not start' }
Start-Sleep 1
if ((& $Program status) -notlike 'Text expansion is on*') { throw 'text expansion died with the job' }

Add-Type -AssemblyName System.Windows.Forms
$form = New-Object Windows.Forms.Form -Property @{ TopMost = $true; Text = 'Lungo test' }
$box = New-Object Windows.Forms.TextBox -Property @{ Multiline = $true; Dock = 'Fill' }
$form.Controls.Add($box)
$form.Show()
$form.Activate()
[void]$box.Focus()
function Wait-Ms($ms) {
    $end = [DateTime]::Now.AddMilliseconds($ms)
    while ([DateTime]::Now -lt $end) { [Windows.Forms.Application]::DoEvents(); Start-Sleep -Milliseconds 5 }
}
function Expect($typed, $wanted) {
    $box.Clear()
    [Test]::Tap(0x24) # Home, so that Lungo forgets the last test
    Wait-Ms 100
    foreach ($c in $typed.ToCharArray()) { [Test]::Press($c); Wait-Ms 30 }
    Wait-Ms 1500
    if ($box.Text -cne $wanted) { throw "typed '$typed', got '$($box.Text)', wanted '$wanted'" }
    "  ok: $typed -> $wanted"
}
Wait-Ms 1000
[Windows.Forms.Clipboard]::SetText('keep me')
Expect 'k:aese' 'käse'
Expect 'Teh cat, ateh teh.' 'The cat, ateh the.'
[Test]::Tap(0x14) # Caps Lock
Expect 'tEH cat ' 'The CAT '
[Test]::Tap(0x14)
Expect 'hi :face!' 'hi 😀!'
Expect ':bx' '<b>x</b>'
Expect 'a:linesb' "aone`r`ntwob"
if ([Windows.Forms.Clipboard]::GetText() -ne 'keep me') { throw 'the clipboard did not come back' }
Expect ':run' '[done]'
& $Program off
Expect ':ae' ':ae'
if (Get-Process ([IO.Path]::GetFileNameWithoutExtension($Program)) -ErrorAction SilentlyContinue) { throw 'the session did not end' }
'ok: Windows'

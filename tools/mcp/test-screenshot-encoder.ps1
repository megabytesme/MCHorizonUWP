param(
    [string]$CargoHome = 'C:\dev\tools\mchorizon-rust\cargo',
    [string]$RustHome = 'C:\dev\tools\mchorizon-rust\rustup',
    [string]$TargetDirectory = 'C:\dev\personal\MCHorizonUWP-ops\mcp-host-test-target',
    [string]$VcVars = 'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvarsall.bat'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$patch = Join-Path $root 'patches\nightly-2026-11-20\horizon-uwp-0.1.19.patch'
$lines = Get-Content -LiteralPath $patch
$start = [Array]::FindIndex($lines, [Predicate[string]]{ param($s) $s -ceq '+    pub fn mcp_png_json(&self) -> Result<String> {' })
if ($start -lt 0) { throw 'Patched screenshot encoder not found.' }
$end = $start + 1
while ($end -lt $lines.Length -and $lines[$end] -cne '+    }') { $end++ }
if ($end -ge $lines.Length) { throw 'Patched screenshot encoder is incomplete.' }
$method = ($lines[$start..$end] | ForEach-Object { if (-not $_.StartsWith('+')) { throw 'Unexpected patch context in encoder.' }; $_.Substring(1) }) -join "`n"
$temp = Join-Path ([IO.Path]::GetTempPath()) ('horizon-mcp-screenshot-test-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path (Join-Path $temp 'src') -Force | Out-Null
@'
[package]
name = "horizon-mcp-screenshot-fixture"
version = "0.0.0"
edition = "2021"
[workspace]
[dependencies]
base64 = "=0.22.1"
png = "=0.18.1"
serde_json = "1"
'@ | Set-Content -LiteralPath (Join-Path $temp 'Cargo.toml') -Encoding UTF8
$prefix = @'
use base64::Engine;
type Result<T> = std::result::Result<T, Box<dyn std::error::Error>>;
struct Image { width:u32, height:u32, rgba:Vec<u8> }
struct PendingScreenshot { image:Image }
impl PendingScreenshot {
    fn rgba(&self) -> Result<&Image> {
        let i=&self.image;
        let len=(i.width as usize).checked_mul(i.height as usize).and_then(|v|v.checked_mul(4));
        if i.width == 0 || i.height == 0 || len != Some(i.rgba.len()) { return Err("invalid RGBA".into()); }
        Ok(i)
    }
'@
$suffix = @'
}
#[test]
fn exact_pixels_round_trip_and_malformed_frame_fails() {
    let pixels=vec![255,0,0,255, 0,255,0,255, 0,0,255,255, 7,8,9,128];
    let shot=PendingScreenshot{image:Image{width:2,height:2,rgba:pixels.clone()}};
    let json:serde_json::Value=serde_json::from_str(&shot.mcp_png_json().unwrap()).unwrap();
    assert_eq!(json["width"],2); assert_eq!(json["height"],2);
    let png=base64::engine::general_purpose::STANDARD.decode(json["png_base64"].as_str().unwrap()).unwrap();
    let mut decoder=png::Decoder::new(std::io::Cursor::new(png)).read_info().unwrap();
    let mut decoded=vec![0;decoder.output_buffer_size().unwrap()];
    let info=decoder.next_frame(&mut decoded).unwrap();
    assert_eq!((info.width,info.height),(2,2)); assert_eq!(&decoded[..info.buffer_size()],&pixels);
    let bad=PendingScreenshot{image:Image{width:2,height:2,rgba:vec![0;15]}};
    assert!(bad.mcp_png_json().is_err());
}
#[test]
fn incompressible_frame_exceeds_the_bounded_response() {
    let mut state=0x12345678u32; let mut pixels=vec![0u8;1500*1500*4];
    for pixel in &mut pixels { state ^= state << 13; state ^= state >> 17; state ^= state << 5; *pixel=state as u8; }
    let shot=PendingScreenshot{image:Image{width:1500,height:1500,rgba:pixels}};
    assert!(shot.mcp_png_json().is_err());
}
'@
[IO.File]::WriteAllText((Join-Path $temp 'src\lib.rs'), "$prefix`n$method`n$suffix", [Text.UTF8Encoding]::new($false))
$cargo = Join-Path $RustHome 'toolchains\1.99.1-x86_64-pc-windows-msvc\bin\cargo.exe'
if (@($cargo,$temp,$VcVars,$TargetDirectory,$CargoHome,$RustHome) | Where-Object { $_ -match '[%"\r\n]' }) { throw 'Unsupported build path characters.' }
$env:CARGO_HOME = $CargoHome; $env:RUSTUP_HOME = $RustHome; $env:CARGO_TARGET_DIR = $TargetDirectory
$cmd = 'call "{0}" x64 >nul && "{1}" test --offline --manifest-path "{2}\Cargo.toml" -j 1' -f $VcVars, $cargo, $temp
& cmd.exe /d /c $cmd
$code = $LASTEXITCODE
Write-Output "Screenshot test directory: $temp; exit: $code"
if ($code -ne 0) { throw 'Source-derived screenshot encoder tests failed.' }

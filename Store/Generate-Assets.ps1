$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$assetDirectory = Join-Path $PSScriptRoot 'Assets'
New-Item -ItemType Directory -Force $assetDirectory | Out-Null
function New-Logo([int]$Width, [int]$Height, [string]$Name) {
    $bitmap = [Drawing.Bitmap]::new($Width, $Height, [Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $graphics = [Drawing.Graphics]::FromImage($bitmap)
    $graphics.SmoothingMode = [Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $graphics.Clear([Drawing.Color]::Transparent)
    $size = [Math]::Min($Width,$Height)
    $scale = $size / 1024.0
    $graphics.TranslateTransform([single](($Width-$size)/2), [single](($Height-$size)/2))
    $graphics.ScaleTransform([single]$scale,[single]$scale)
    $tile = [Drawing.Drawing2D.GraphicsPath]::new()
    $tile.AddArc(96,96,392,392,180,90)
    $tile.AddArc(536,96,392,392,270,90)
    $tile.AddArc(536,536,392,392,0,90)
    $tile.AddArc(96,536,392,392,90,90)
    $tile.CloseFigure()
    $gradient = [Drawing.Drawing2D.LinearGradientBrush]::new([Drawing.Rectangle]::new(96,96,832,832),[Drawing.ColorTranslator]::FromHtml('#294B86'),[Drawing.ColorTranslator]::FromHtml('#0C172A'),45)
    $graphics.FillPath($gradient,$tile)
    $edge = [Drawing.Pen]::new([Drawing.Color]::FromArgb(70,122,167,225),12)
    $graphics.DrawPath($edge,$tile)
    $blue = [Drawing.Pen]::new([Drawing.ColorTranslator]::FromHtml('#72BBFF'),84)
    $green = [Drawing.Pen]::new([Drawing.ColorTranslator]::FromHtml('#79E8CD'),84)
    $blue.StartCap = $blue.EndCap = [Drawing.Drawing2D.LineCap]::Round
    $green.StartCap = $green.EndCap = [Drawing.Drawing2D.LineCap]::Round
    $upper = [Drawing.Drawing2D.GraphicsPath]::new()
    $upper.AddBezier(300,440,300,246,730,246,730,440)
    $lower = [Drawing.Drawing2D.GraphicsPath]::new()
    $lower.AddBezier(730,584,730,778,300,778,300,584)
    $graphics.DrawPath($blue,$upper)
    $graphics.DrawPath($green,$lower)
    $blueBrush = [Drawing.SolidBrush]::new($blue.Color)
    $greenBrush = [Drawing.SolidBrush]::new($green.Color)
    $whiteBrush = [Drawing.SolidBrush]::new([Drawing.ColorTranslator]::FromHtml('#f0f4fa'))
    $graphics.FillPolygon($blueBrush,[Drawing.PointF[]]@([Drawing.PointF]::new(646,424),[Drawing.PointF]::new(730,530),[Drawing.PointF]::new(814,424)))
    $graphics.FillPolygon($greenBrush,[Drawing.PointF[]]@([Drawing.PointF]::new(216,600),[Drawing.PointF]::new(300,494),[Drawing.PointF]::new(384,600)))
    $hub = [Drawing.Drawing2D.GraphicsPath]::new()
    $hub.AddArc(430,422,72,72,180,90); $hub.AddArc(522,422,72,72,270,90)
    $hub.AddArc(522,530,72,72,0,90); $hub.AddArc(430,530,72,72,90,90); $hub.CloseFigure()
    $graphics.FillPath($whiteBrush,$hub)
    $slots = [Drawing.Pen]::new([Drawing.ColorTranslator]::FromHtml('#294B70'),14)
    $slots.StartCap = $slots.EndCap = [Drawing.Drawing2D.LineCap]::Round
    $graphics.DrawLine($slots,477,480,547,480); $graphics.DrawLine($slots,477,544,547,544)
    $bitmap.Save((Join-Path $assetDirectory $Name),[Drawing.Imaging.ImageFormat]::Png)
    $graphics.Dispose(); $blue.Dispose(); $green.Dispose(); $blueBrush.Dispose(); $greenBrush.Dispose(); $whiteBrush.Dispose()
    $tile.Dispose(); $gradient.Dispose(); $edge.Dispose(); $upper.Dispose(); $lower.Dispose(); $hub.Dispose(); $slots.Dispose()
    $bitmap.Dispose()
}
foreach ($scale in @(100,125,150,200,400)) {
    foreach ($item in @(@('StoreLogo',50,50),@('Square44x44Logo',44,44),@('Square150x150Logo',150,150),@('Square310x310Logo',310,310),@('Wide310x150Logo',310,150))) {
        New-Logo ([int][Math]::Round($item[1]*$scale/100,[MidpointRounding]::AwayFromZero)) ([int][Math]::Round($item[2]*$scale/100,[MidpointRounding]::AwayFromZero)) "$($item[0]).scale-$scale.png"
        if ($scale -eq 100) { Copy-Item -LiteralPath (Join-Path $assetDirectory "$($item[0]).scale-$scale.png") -Destination (Join-Path $assetDirectory "$($item[0]).png") -Force }
    }
}
# PNG-backed multi-resolution ICO. No external renderer or image service is needed.
$sizes = @(16,24,32,48,64,128,256)
$stream = [IO.File]::Create((Join-Path $assetDirectory 'App.ico'))
$writer = [IO.BinaryWriter]::new($stream)
$writer.Write([uint16]0); $writer.Write([uint16]1); $writer.Write([uint16]$sizes.Count)
$images = @()
foreach ($size in $sizes) {
    New-Logo $size $size "Square44x44Logo.targetsize-$size`_altform-unplated.png"
    $images += ,([IO.File]::ReadAllBytes((Join-Path $assetDirectory "Square44x44Logo.targetsize-$size`_altform-unplated.png")))
}
$offset = 6 + 16*$sizes.Count
for ($index=0; $index -lt $sizes.Count; $index++) {
    $dimension = if ($sizes[$index] -eq 256) { 0 } else { $sizes[$index] }
    $writer.Write([byte]$dimension); $writer.Write([byte]$dimension); $writer.Write([byte]0); $writer.Write([byte]0)
    $writer.Write([uint16]1); $writer.Write([uint16]32); $writer.Write([uint32]$images[$index].Length); $writer.Write([uint32]$offset)
    $offset += $images[$index].Length
}
foreach ($bytes in $images) { $writer.Write([byte[]]$bytes) }
$writer.Dispose()
Write-Host 'Generated Store tile assets and application icon.'

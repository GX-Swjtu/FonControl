$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$pieces = foreach ($size in @(16,20,24,32,48,64,128,256)) {
    $bmp = [System.Drawing.Bitmap]::new($size, $size)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $g.ScaleTransform($size/100.0, $size/100.0)
    $back = [System.Drawing.SolidBrush]::new([System.Drawing.Color]::FromArgb(8,105,98))
    $ice = [System.Drawing.SolidBrush]::new([System.Drawing.Color]::FromArgb(223,255,239))
    $g.FillEllipse($back,1,1,98,98)
    $g.TranslateTransform(50,50)
    for ($i = 0; $i -lt 5; $i++) {
        $path = [System.Drawing.Drawing2D.GraphicsPath]::new()
        $path.AddBezier(-5,-11,-12,-24,4,-46,21,-32)
        $path.AddBezier(21,-32,31,-19,12,-24,5,-10)
        $path.CloseFigure()
        $g.FillPath($ice,$path)
        $path.Dispose()
        $g.RotateTransform(72)
    }
    $g.FillEllipse($ice,-7,-7,14,14)
    $mem = [System.IO.MemoryStream]::new()
    $bmp.Save($mem,[System.Drawing.Imaging.ImageFormat]::Png)
    [pscustomobject]@{Size=$size;Data=$mem.ToArray()}
    $mem.Dispose(); $g.Dispose(); $bmp.Dispose(); $back.Dispose(); $ice.Dispose()
}
$w = [IO.BinaryWriter]::new([IO.File]::Create((Join-Path $PSScriptRoot 'fan.ico')))
try {
    $w.Write([uint16]0); $w.Write([uint16]1); $w.Write([uint16]$pieces.Count)
    $offset=6+16*$pieces.Count
    foreach ($p in $pieces) {
        $w.Write([byte]($p.Size%256)); $w.Write([byte]($p.Size%256)); $w.Write([uint16]0)
        $w.Write([uint16]1); $w.Write([uint16]32)
        $w.Write([int]$p.Data.Length); $w.Write([int]$offset)
        $offset+=$p.Data.Length
    }
    foreach ($p in $pieces) { $w.Write([byte[]]$p.Data) }
} finally { $w.Dispose() }

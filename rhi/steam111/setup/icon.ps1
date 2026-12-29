# Generate the small sun and reflected-ray mark in Windows icon sizes.
param([Parameter(Mandatory)][string]$Out)
Add-Type -AssemblyName System.Drawing
$sizes = 16,24,32,48,64,128,256
$frames = foreach ($n in $sizes) {
    $bmp = [Drawing.Bitmap]::new($n,$n)
    $ctx = [Drawing.Graphics]::FromImage($bmp)
    $ctx.SmoothingMode = [Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $ctx.ScaleTransform(($n / 64.0), ($n / 64.0))
    $night = [Drawing.SolidBrush]::new([Drawing.ColorTranslator]::FromHtml('#0C303D'))
    $gold = [Drawing.SolidBrush]::new([Drawing.ColorTranslator]::FromHtml('#FFD37D'))
    $ray = [Drawing.Pen]::new([Drawing.ColorTranslator]::FromHtml('#7CE6CF'),4.5)
    $ray.LineJoin = [Drawing.Drawing2D.LineJoin]::Round
    $ctx.FillEllipse($night,1,1,62,62)
    $ctx.FillEllipse($gold,32,10,18,18)
    $ctx.DrawLines($ray,[Drawing.Point[]]@([Drawing.Point]::new(10,23),[Drawing.Point]::new(31,42),[Drawing.Point]::new(55,27)))
    $ctx.FillEllipse($gold,26,37,10,10)
    $bytes = [IO.MemoryStream]::new()
    $bmp.Save($bytes,[Drawing.Imaging.ImageFormat]::Png)
    [pscustomobject]@{Size=$n; Data=$bytes.ToArray()}
    foreach ($item in $ctx,$bmp,$ray,$gold,$night,$bytes) { $item.Dispose() }
}
$writer = [IO.BinaryWriter]::new([IO.File]::Create($Out))
try {
    $writer.Write([uint16]0)
    $writer.Write([uint16]1)
    $writer.Write([uint16]$frames.Count)
    $offset = 6 + 16*$frames.Count
    foreach ($frame in $frames) {
        $writer.Write([byte]($frame.Size % 256))
        $writer.Write([byte]($frame.Size % 256))
        $writer.Write([uint16]0)
        $writer.Write([uint16]1)
        $writer.Write([uint16]32)
        $writer.Write([uint32]$frame.Data.Length)
        $writer.Write([uint32]$offset)
        $offset += $frame.Data.Length
    }
    foreach ($frame in $frames) { $writer.Write([byte[]]$frame.Data) }
} finally { $writer.Dispose() }

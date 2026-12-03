// Draws stdin text (a PANDO-QR line or JSON) as a QR code in the terminal. macOS only, no dependencies.
import CoreImage
import Foundation
var text = String(decoding: FileHandle.standardInput.readDataToEndOfFile(), as: UTF8.self)
if let r = text.range(of: "PANDO-QR ") { text = String(text[r.upperBound...]) }
text = String(text.split(whereSeparator: \.isNewline).first ?? "").trimmingCharacters(in: .whitespaces)
let f = CIFilter(name: "CIQRCodeGenerator")!
f.setValue(Data(text.utf8), forKey: "inputMessage")
f.setValue("L", forKey: "inputCorrectionLevel")
let cg = CIContext().createCGImage(f.outputImage!, from: f.outputImage!.extent)!
let w = cg.width, h = cg.height
var px = [UInt8](repeating: 255, count: w * h)
let ctx = CGContext(data: &px, width: w, height: h, bitsPerComponent: 8, bytesPerRow: w,
                    space: CGColorSpaceCreateDeviceGray(), bitmapInfo: CGImageAlphaInfo.none.rawValue)!
ctx.draw(cg, in: CGRect(x: 0, y: 0, width: w, height: h))
let m = 4
func dark(_ x: Int, _ y: Int) -> Bool { x >= 0 && y >= 0 && x < w && y < h && px[y * w + x] < 128 }
// Black on white with half blocks, so it scans on any terminal theme.
for y in stride(from: -m, to: h + m, by: 2) {
    var line = "\u{1B}[47m\u{1B}[30m"
    for x in -m..<(w + m) {
        switch (dark(x, y), dark(x, y + 1)) {
        case (true, true): line += "█"
        case (true, false): line += "▀"
        case (false, true): line += "▄"
        default: line += " "
        }
    }
    print(line + "\u{1B}[0m")
}

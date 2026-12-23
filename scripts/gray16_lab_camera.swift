// shoot <camera name> : reads lines "path n" on stdin, averages n frames after a 3-frame drop, writes raw
// 16-bit gray PGM-like (P6 16-bit) and prints the path. Exposure, focus and white balance lock after "LOCK".
import AVFoundation
import CoreVideo
import Foundation

final class Grab: NSObject, AVCaptureVideoDataOutputSampleBufferDelegate {
  let cond = NSCondition()
  var want = 0, skip = 0, got = 0, w = 0, h = 0
  var acc: [UInt32] = []
  func captureOutput(_ o: AVCaptureOutput, didOutput b: CMSampleBuffer, from c: AVCaptureConnection) {
    cond.lock(); defer { cond.unlock() }
    if want == 0 { return }
    if skip > 0 { skip -= 1; return }
    guard let px = CMSampleBufferGetImageBuffer(b) else { return }
    CVPixelBufferLockBaseAddress(px, .readOnly); defer { CVPixelBufferUnlockBaseAddress(px, .readOnly) }
    w = CVPixelBufferGetWidth(px); h = CVPixelBufferGetHeight(px)
    let stride = CVPixelBufferGetBytesPerRow(px)
    let p = CVPixelBufferGetBaseAddress(px)!.assumingMemoryBound(to: UInt8.self)
    if acc.count != w * h * 3 { acc = [UInt32](repeating: 0, count: w * h * 3) }
    acc.withUnsafeMutableBufferPointer { a in
      for y in 0..<h { let r = p + y * stride; let o = y * w * 3
        for x in 0..<w { a[o + x*3] += UInt32(r[x*4+2]); a[o + x*3+1] += UInt32(r[x*4+1]); a[o + x*3+2] += UInt32(r[x*4]) } }
    }
    got += 1
    if got >= want { want = 0; cond.signal() }
  }
}
setbuf(stdout, nil)
let name = CommandLine.arguments[1]
guard let dev = AVCaptureDevice.DiscoverySession(deviceTypes: [.external, .continuityCamera, .builtInWideAngleCamera], mediaType: .video, position: .unspecified).devices.first(where: { $0.localizedName == name }) else { print("ERR no camera"); exit(1) }
let s = AVCaptureSession(); s.beginConfiguration()
s.addInput(try AVCaptureDeviceInput(device: dev))
let out = AVCaptureVideoDataOutput(); out.videoSettings = [kCVPixelBufferPixelFormatTypeKey as String: kCVPixelFormatType_32BGRA]
let g = Grab(); out.setSampleBufferDelegate(g, queue: DispatchQueue(label: "g")); s.addOutput(out); s.commitConfiguration()
do { try dev.lockForConfiguration()
  if let f = dev.formats.filter({ CMVideoFormatDescriptionGetDimensions($0.formatDescription).height >= 1080 }).max(by: { CMVideoFormatDescriptionGetDimensions($0.formatDescription).width < CMVideoFormatDescriptionGetDimensions($1.formatDescription).width }) { dev.activeFormat = f }
  dev.unlockForConfiguration() } catch {}
s.startRunning(); Thread.sleep(forTimeInterval: 3)
print("READY", dev.activeFormat.formatDescription, "lockable exposure=\(dev.isExposureModeSupported(.locked)) wb=\(dev.isWhiteBalanceModeSupported(.locked)) focus=\(dev.isFocusModeSupported(.locked))".replacingOccurrences(of: "\n", with: " "))
while let line = readLine() {
  if line == "LOCK" {
    do { try dev.lockForConfiguration()
      if dev.isExposureModeSupported(.locked) { dev.exposureMode = .locked }
      if dev.isWhiteBalanceModeSupported(.locked) { dev.whiteBalanceMode = .locked }
      if dev.isFocusModeSupported(.locked) { dev.focusMode = .locked }
      dev.unlockForConfiguration(); print("LOCKED") } catch { print("ERR lock \(error)") }
    continue
  }
  let p = line.split(separator: " "); let n = p.count > 1 ? Int(p[1])! : 10
  g.cond.lock(); g.acc = []; g.got = 0; g.skip = 3; g.want = n
  let ok = g.cond.wait(until: Date().addingTimeInterval(20)); g.cond.unlock()
  if !ok { print("ERR timeout"); continue }
  var d = Data("P6\n\(g.w) \(g.h)\n65535\n".utf8); d.reserveCapacity(g.w * g.h * 6 + 32)
  var bytes = [UInt8](repeating: 0, count: g.acc.count * 2)
  for i in 0..<g.acc.count { let v = g.acc[i] * 257 / UInt32(n); bytes[i*2] = UInt8(v >> 8); bytes[i*2+1] = UInt8(v & 255) }
  d.append(contentsOf: bytes); try! d.write(to: URL(fileURLWithPath: String(p[0]))); print("OK", p[0])
}

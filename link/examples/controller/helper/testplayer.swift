// testplayer: a silent media player for checking the Controller end to end (link/examples/controller/README.md):
// it plays silence, so macOS makes it the "Now Playing" app that the play/pause media key goes to, and prints a line
// with the time (ms since 1970) every time the key toggles it. Ctrl-C stops it.
import AVFoundation
import Foundation
import MediaPlayer

setvbuf(stdout, nil, _IOLBF, 0)
// one second of silence, looped
let rate = 44100.0
let fmt = AVAudioFormat(standardFormatWithSampleRate: rate, channels: 1)!
let buf = AVAudioPCMBuffer(pcmFormat: fmt, frameCapacity: AVAudioFrameCount(rate))!
buf.frameLength = buf.frameCapacity
let engine = AVAudioEngine()
let node = AVAudioPlayerNode()
engine.attach(node)
engine.connect(node, to: engine.mainMixerNode, format: fmt)
try engine.start()
node.scheduleBuffer(buf, at: nil, options: .loops)
node.play()
var playing = true

let info = MPNowPlayingInfoCenter.default()
func publish() {
    info.nowPlayingInfo = [MPMediaItemPropertyTitle: "figOS Controller test", MPNowPlayingInfoPropertyPlaybackRate: playing ? 1.0 : 0.0]
    info.playbackState = playing ? .playing : .paused
}
publish()
func toggled(_ what: String) -> MPRemoteCommandHandlerStatus {
    playing = what == "play" ? true : what == "pause" ? false : !playing
    if playing { node.play() } else { node.pause() }
    publish()
    print("\(Int64(Date().timeIntervalSince1970 * 1000)) \(what) → \(playing ? "playing" : "paused")")
    return .success
}
let cc = MPRemoteCommandCenter.shared()
cc.togglePlayPauseCommand.addTarget { _ in toggled("toggle") }
cc.playCommand.addTarget { _ in toggled("play") }
cc.pauseCommand.addTarget { _ in toggled("pause") }
print("testplayer: playing silence; press play/pause")
RunLoop.main.run()

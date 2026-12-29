// Prints default output volume, mute state, Bluetooth transport flag, and device name via CoreAudio
// so bar plugins never invoke osascript or open a WindowServer connection.
import AudioToolbox
import CoreAudio
import Foundation

func defaultOutputDevice() -> AudioDeviceID {
    var deviceID = AudioDeviceID(0)
    var size = UInt32(MemoryLayout<AudioDeviceID>.size)
    var address = AudioObjectPropertyAddress(
        mSelector: kAudioHardwarePropertyDefaultOutputDevice,
        mScope: kAudioObjectPropertyScopeGlobal,
        mElement: kAudioObjectPropertyElementMain
    )
    let status = AudioObjectGetPropertyData(
        AudioObjectID(kAudioObjectSystemObject),
        &address, 0, nil, &size, &deviceID
    )
    return status == noErr ? deviceID : AudioDeviceID(0)
}

func outputVolume(device: AudioDeviceID) -> Int {
    var vol: Float32 = 0
    var size = UInt32(MemoryLayout<Float32>.size)
    var address = AudioObjectPropertyAddress(
        mSelector: kAudioHardwareServiceDeviceProperty_VirtualMainVolume,
        mScope: kAudioDevicePropertyScopeOutput,
        mElement: kAudioObjectPropertyElementMain
    )
    if AudioObjectHasProperty(device, &address),
       AudioObjectGetPropertyData(device, &address, 0, nil, &size, &vol) == noErr {
        return Int((vol * 100.0).rounded())
    }
    for elem: UInt32 in [kAudioObjectPropertyElementMain, 1, 2] {
        var chAddr = AudioObjectPropertyAddress(
            mSelector: kAudioDevicePropertyVolumeScalar,
            mScope: kAudioDevicePropertyScopeOutput,
            mElement: elem
        )
        if AudioObjectHasProperty(device, &chAddr),
           AudioObjectGetPropertyData(device, &chAddr, 0, nil, &size, &vol) == noErr {
            return Int((vol * 100.0).rounded())
        }
    }
    return 0
}

func outputMuted(device: AudioDeviceID) -> Bool {
    for elem: UInt32 in [kAudioObjectPropertyElementMain, 1, 2] {
        var muted: UInt32 = 0
        var size = UInt32(MemoryLayout<UInt32>.size)
        var address = AudioObjectPropertyAddress(
            mSelector: kAudioDevicePropertyMute,
            mScope: kAudioDevicePropertyScopeOutput,
            mElement: elem
        )
        if AudioObjectHasProperty(device, &address),
           AudioObjectGetPropertyData(device, &address, 0, nil, &size, &muted) == noErr {
            return muted != 0
        }
    }
    return false
}

func isBluetoothOutput(device: AudioDeviceID) -> Bool {
    var transport: UInt32 = 0
    var size = UInt32(MemoryLayout<UInt32>.size)
    var address = AudioObjectPropertyAddress(
        mSelector: kAudioDevicePropertyTransportType,
        mScope: kAudioObjectPropertyScopeGlobal,
        mElement: kAudioObjectPropertyElementMain
    )
    guard AudioObjectGetPropertyData(device, &address, 0, nil, &size, &transport) == noErr else {
        return false
    }
    return transport == kAudioDeviceTransportTypeBluetooth
        || transport == kAudioDeviceTransportTypeBluetoothLE
}

func deviceName(device: AudioDeviceID) -> String {
    var name: Unmanaged<CFString>?
    var size = UInt32(MemoryLayout<Unmanaged<CFString>?>.size)
    var address = AudioObjectPropertyAddress(
        mSelector: kAudioObjectPropertyName,
        mScope: kAudioObjectPropertyScopeGlobal,
        mElement: kAudioObjectPropertyElementMain
    )
    guard AudioObjectGetPropertyData(device, &address, 0, nil, &size, &name) == noErr,
          let cfName = name?.takeRetainedValue() else {
        return ""
    }
    return cfName as String
}

let dev = defaultOutputDevice()
if dev == 0 {
    print("0 false false")
    print("")
} else {
    print("\(outputVolume(device: dev)) \(outputMuted(device: dev)) \(isBluetoothOutput(device: dev))")
    print(deviceName(device: dev))
}

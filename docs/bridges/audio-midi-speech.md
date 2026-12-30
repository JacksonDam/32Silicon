# Audio, MIDI and speech bridges

This page covers the audio, MIDI and speech functions the host still exports and the generator left out (`p2-audio-midi-speech`, 166 names, plus the calls that share their objects). It follows the model of [`specs/sound-manager.md`](../specs/sound-manager.md) and [`specs/sound-components.md`](../specs/sound-components.md): AudioUnits, AUGraphs, AudioComponents, converters and audio files are host objects behind guest handles, and every path that reaches an output device passes through an `audio_tap` (`src/bridge/audio.c`), which measures, captures (`S32_AUDIO_CAPTURE`) and silences (`S32_MUTE`) it.

## Units, graphs and codecs (`audio_unit.c`, `audio_codec.c`, `audio_hal.c`)

- **AUGraph connections.** `AUGraphGetNumberOfConnections`, `AUGraphGetConnectionInfo`, `AUGraphCountNodeConnections` and `AUGraphGetNodeConnections` forward to the host graph. `AudioUnitNodeConnection` (four 32-bit fields) has the same layout on both sides, so the guest's array is passed as it is.
- **Subgraphs.** `AUGraphNewNodeSubGraph` and `AUGraphIsNodeSubGraph` forward. `AUGraphGetNodeInfoSubGraph` returns a graph record for the host subgraph, made once per host graph and marked *borrowed*: every graph call works on it, and `DisposeAUGraph` on it returns `noErr` and leaves the host subgraph to its parent. A record found again by `NewAUGraph` (a host graph value reused after its parent was disposed) loses the mark. Graph records are now kept in a list so the same host graph always gives the same handle.
- **MusicDevice.** `MusicDeviceMIDIEvent`, `SysEx`, `StartNote`, `StopNote`, `PrepareInstrument` and `ReleaseInstrument` take the unit's host instance. `MusicDeviceNoteParams` has the same layout (`argCount`, two floats, then `{ID, value}` pairs); the note ID is read and written as a 32-bit cell. A synth makes sound only through an output unit, whose tap measures and mutes it; the test plays the DLS synth through a graph with a default output, muted.
- **`AudioComponentInstanceCanDo`** takes the unit's host instance.
- **Properties the host lost or answers differently** are kept in the unit's record and answer as on Mac OS X 10.7.5: `kAudioUnitProperty_SampleRateConverterComplexity`, `kAudioUnitProperty_HostCallbacks` (16 bytes) and the CPU load. The callback properties can be set but not read. A failed get stores size 0; a value buffer that is too small gives `kAudioUnitErr_InvalidPropertyValue`.
- **Factory presets.** `kAudioUnitProperty_FactoryPresets` gives a CFArray of pointers to 8-byte guest `AUPreset`s, one per host preset for the whole run, so they stay valid after the array is released.
- **Players** (`audio_players.c`). `kAudioUnitProperty_ScheduledFileIDs`, `ScheduledFileRegion` (92 bytes) and `ScheduleAudioSlice` (92 bytes) are rebuilt for the host, with completion routines that call the guest's. A region's completion gets a copy of the region; a slice's gets the guest's own structure with its flags updated. The unit's records live until it is disposed of.
- **AudioCodec.** A codec is an AudioComponent instance like any other (`AudioComponentInstanceNew` or the Component Manager), so its handle is a unit record and the calls use its host instance. Data, packet descriptions (16 bytes on both sides) and formats pass through. Converted properties:
  - `'lnam'`, `'lmak'`, `'lfor'` (CFString) and `'acs '` (CFDictionary) are 4-byte CF handles for the guest.
  - `'acfi'` (`AudioFormatInfo`) is 48 bytes for the guest, 56 on the host: the ASBD, the cookie pointer and its size are copied in and the ASBD back.
  - `'acfl'` takes an `AudioCodecMagicCookieInfo` in its first 8 guest bytes (16 on the host) and returns `AudioFormatListItem`s of 44 bytes (48 on the host).
  - `GetPropertyInfo` reports these guest sizes.
- **Device listeners.** The host refuses a second listener on the same device property from the same address, so `AudioHardwareAddPropertyListener`, `AudioDeviceAddPropertyListener` and `AudioStreamAddPropertyListener` put one host listener on every property of the object and tell the program's listeners apart themselves, with the wildcards of `AudioHardware.h`. A listener added twice is `'nope'`. `AudioDeviceCreateIOProcID` with a proc the device already has is `'nope'` too, and so are the start and stop of an unknown one.
- **Blocks.** `AudioDeviceCreateIOProcIDWithBlock` and the `AudioObject` listener blocks (10.7) take a copy of the program's block. On a queue the program names they run there; without one an IO block runs on the device's thread and a listener on the HAL's. `AudioObjectRemovePropertyListenerBlock` finds the listener by the block that was added.
- **Processing without a graph.** `AudioUnitProcess` and `AudioUnitProcessMultiple` (10.7) convert the buffer lists; the data stays in guest memory.
- **AudioHardwareService.** The seven calls take the same paths as the `AudioObject` calls (`API_SERVICE` in the HAL target), so CF values, translations and listener address lists are converted the same way. `AudioHardwareServiceSetPropertyData` forwards, as `AudioObjectSetPropertyData` does; tests only read.
- **`AudioDeviceRead`** converts the buffer list (data stays in guest memory) and forwards. Input comes from a device only when the guest has started an input IOProc on it.

## Audio files (`audio_toolbox.c`)

- **Creating.** `AudioFileCreateWithURL` and `ExtAudioFileCreateWithURL` forward with the guest's URL. The FSRef calls become URL calls: `AudioFileCreate` and `ExtAudioFileCreateNew` join the parent's path and the name, return `dupFNErr` (−48) when that path exists (the host's own `AudioFileCreate` does this even with `kAudioFileFlags_EraseFile`), create through the URL call, and store the new file in the guest's `FSRef`. `AudioFileInitialize` is `AudioFileCreateWithURL` with `kAudioFileFlags_EraseFile` on the FSRef's path.
- **Writing.** `AudioFileWriteBytes` and `AudioFileWritePackets` pass guest data, packet descriptions and the 64-bit offset (two stack words) through. `AudioFileOptimize` and the five user-data calls forward with 32-bit cells. `ExtAudioFileWriteAsync` converts the buffer list to a host one pointing at guest data; the host copies it before returning, and a NULL list initialises the asynchronous writer as documented.
- **Callbacks.** `AudioFileInitializeWithCallbacks` uses the same file records and read, write, size and set-size trampolines as `AudioFileOpenWithCallbacks`: the host's data is copied through a guest scratch buffer, and the 64-bit position goes to the guest as two words.
- **Properties.** `AudioFileGetProperty`, `GetPropertyInfo` and `SetProperty` now share helpers with the file component calls: CF properties (`'info'`, `'aart'`) are 4-byte handles, and `AudioFramePacketTranslation` is 20 bytes for the guest and 24 on the host. The global-info calls share helpers the same way.
- **AudioFileStream.** `AudioFileStreamOpen` registers a record with the guest's client data and two procs, and gives the guest `handle_for_opaque(stream)`, the handle the generated `ParseBytes`, `Seek` and `SetProperty` already use. The property listener receives that handle and a guest cell for `ioFlags`, copied back after the call. The packets proc receives the data where it is when the host points into guest memory (usually inside the guest's `ParseBytes` buffer), and otherwise a guest copy, with the packet descriptions copied too. `AudioFileStreamClose` frees the record. `AudioFileStreamGetProperty` and `GetPropertyInfo` are now hand-written to convert `'flst'` (44-byte `AudioFormatListItem`s) and `'frpk'`/`'pkfr'` (20-byte translations).
- **Errors** are Mac OS X 10.7.5's: a missing file is `fnfErr` (−43) for `AudioFileOpen`, `OpenURL` and their `ExtAudioFile` forms, a file made in a missing folder `kAudioFilePermissionsError` (`'prm?'`), closing nothing −38, and a client format an `ExtAudioFile` cannot convert `'fmt?'`. `kExtAudioFileProperty_AudioFile` gives the program an `AudioFileID` it can use with the `AudioFile` calls.
- **`GetNameFromSoundBank`** is `CopyNameFromSoundBank` with the FSRef's path as a URL; the name is owned by the caller, as the header says.

### File components

`AudioFileComponent` instances are AudioComponent instances (type `'afil'`), so their handles are unit records. The host has one, the QuickTime movie component `'MooV'`.

- **Forwarded with conversions:** `CreateURL`, `OpenURL` (the file descriptor is a host descriptor, as every guest descriptor is), `CloseFile`, `Optimize`, `ReadBytes`, `WriteBytes`, `ReadPackets`, `ReadPacketData`, `WritePackets`, the property and global-info calls (as for `AudioFile`), the user-data calls, `ExtensionIsThisFormat` (CF string in) and `FileDataIsThisFormat`.
- **Callbacks.** `OpenWithCallbacks` and `InitializeWithCallbacks` keep a file record per component instance, replaced by the next open and freed by `CloseFile`.
- **Deprecated calls converted to their replacements.** The host's movie component answers `badComponentSelector` to the 10.4 calls, so:
  - `Create(parent, name)` is `CreateURL` on the joined path, with `dupFNErr` for an existing file as above, and stores the new `FSRef`;
  - `Initialize(fsref)` removes the file and calls `CreateURL` on its path;
  - `OpenFile(fsref, permissions, refnum)` is `OpenURL` on the path with no descriptor (−1); the guest's refnum stays the guest's;
  - `FileIsThisFormat(refnum)` reads the first 64 KB of the fork (the File Manager's host descriptor) and calls `FileDataIsThisFormat`; an unknown refnum gives `rfNumErr` (−51);
  - `DataIsThisFormat(callbacks)` forwards, and when the host answers `badComponentSelector`, reads the first 64 KB through the guest's read proc and calls `FileDataIsThisFormat`.
- **Fast dispatch table** (`kAudioFileComponent_FastDispatchTable`, `'fdft'`) is a table of host function pointers; the guest gets `kAudioFileUnsupportedPropertyError` (see [Documented failures](#documented-failures)). The host refuses it too.

## Toolbox odds and ends (`audio_misc.c`)

- **`CAShow` and `CAShowFile`** find the host object behind the guest handle: a graph, a unit, a MusicPlayer object (`music.c`), or an audio file, extended audio file or converter. An unknown handle prints nothing. `CAShowFile` takes the host `FILE` of the guest's stream (`bridge_host_file`). `CAShow` is `CAShowFile` on the program's standard output, since the host's own `CAShow` no longer prints there.
- **CAClock.** `CAClockRef` is the generator's opaque handle (`handle_for_opaque`), so these calls use `handle_host`. `CAClockAddListener` registers a record whose host trampoline calls the guest proc with its user data and the message; `param` is passed as NULL, since the header says no message has a value. `CAClockRemoveListener` matches the proc and user data. `CABarBeatTime` (12 bytes) and `CAClockBeats` (a double, two stack words) pass as they are.
- **AudioServices properties** carry a `SystemSoundID` specifier and a `UInt32` value, the same on both sides, and forward.
- **OpenAL proc addresses.** `alGetProcAddress` and `alcGetProcAddress` ask the host (with `alcGetProcAddress(NULL, name)` for the second) whether the function exists, and then return the guest address of the bridge with that name, or NULL with a warning when nothing bridges it. The macOS extensions are bridged so that their addresses resolve: `alBufferDataStatic` (the data stays in guest memory, which the host reads directly, as the extension requires), the rendering-quality, channel-count, mixer-bus and mixer-rate setters and getters, the source rendering quality, `alSourceAddNotification`/`alSourceRemoveNotification` (a record per source, notification, proc and user data, whose host trampoline calls the guest), and the ASA source and listener getters and setters (plain data).

## OpenAL (`openal.c`)

The host's `OpenAL.framework` plays. These calls differ from 10.7.5's and are corrected around it:

- **Buffers.** `alBufferData` takes 0 bytes (the buffer reads back size 0). `alSourceUnqueueBuffers` for buffers that have not finished is `AL_INVALID_OPERATION` and changes nothing; the host silently took them off the queue. A negative count is `AL_INVALID_VALUE`. A source is `AL_STREAMING` as soon as a buffer is queued, and `alSourceRewind` puts its offset at 0.
- **Errors.** `alGetError` keeps the first error; `alIsBuffer` and `alBufferData` record `AL_INVALID_NAME` for a name that is not a buffer. `alcMakeContextCurrent` with an unknown context keeps the current one.
- **Capture.** `alcCapture*` never reaches the host's microphone. It records what `S32_SOUND_INPUT` names, under the [Sound Manager's rule](../specs/sound-manager.md#sound-input), through `snd_input_open` in `sound_input.c`; with nothing named there is no capture device. The ring holds one sample less than the program asked for. Samples left after `alcCaptureStop` can still be read, as the OpenAL specification says; 10.7.5 drops them.
- **Muted runs** keep the host listener's gain at 0 and give the program back the gain it set.

## Parameter and event listeners (`au_listener.c`)

- **Listeners are records.** `AUListenerCreate`, `AUEventListenerCreate` and their dispatch-queue forms make a host listener whose refcon is a runtime record (the guest proc and user data, or a copy of the guest block made with the guest's `_Block_copy`). The guest holds a handle to the record. `AUListenerDispose`, hand-written over the generated one, disposes of the host listener and drops the handle; the record stays, marked dead, so a notification already queued on a dispatch queue finds it and does nothing.
- **Run loops and queues.** The guest's run loop and mode are CF handles, converted to the host objects; notifications arrive when the guest runs that run loop. A guest dispatch queue is converted with `dispatch.c`'s mapping (`s32_dispatch_queue_host`), and the host block calls the guest block's `invoke` with the block and the arguments. A host thread that has never run guest code gets a 512 KB guest stack first, as dispatch workers do.
- **Structures.** The guest's `AudioUnitParameter` is 16 bytes (`AudioUnit`, ID, scope, element) and the host's 24; `AudioUnitEvent` is 20 bytes and 32. In both directions the unit is a guest unit handle on one side and its host instance on the other (`s32_au_handle_for_host` wraps a host unit the guest has not seen, as a borrowed record). In callbacks the structure is in a guest block allocated for the call.
- **Objects.** The `inObject` and `inSendingObject` pointers are only compared and handed back, so a guest value passes as an integer-valued host pointer and comes back unchanged; a host pointer above 4 GB, which the guest cannot have sent, reaches the guest as NULL.
- **Values.** Float arguments pass as their bit patterns; the `Float32` results of `AUParameterValueFromLinear` and `ValueToLinear` return in `st(0)`. `AUParameterFormatValue` writes into the guest's buffer (at least 32 bytes) and returns the guest pointer. An event's 64-bit host time reaches the guest as two words.

## Audio queues (`audio_queue.c`)

### Output: host queues with a processing tap

An output queue is a host `AudioQueue` behind a runtime record. When sound is muted or captured, it reaches the device only through an `audio_tap`:

- **The tap.** When the queue is created under `S32_MUTE` or `S32_AUDIO_CAPTURE`, the runtime installs a host *processing tap* on it (`AudioQueueProcessingTapNew`, `kAudioQueueProcessingTap_PostEffects`, not a siphon). Its callback fetches the queue's audio with `AudioQueueProcessingTapGetSourceAudio` and passes it to `audio_tap_process` (kind `queue`), which measures and captures it and, under `S32_MUTE`, zeroes it. A non-siphon tap's output replaces the queue's output: a native probe in offline rendering mode showed every rendered sample equal to what the tap wrote. The tap reports the processing format (32-bit float, deinterleaved, at the queue's rate), which becomes the tap's capture format.
- **No tap otherwise.** With a tap, the host takes 4096 frames at a time. A program that keeps no more than that queued, such as Left 4 Dead 2 with sixteen buffers of 256 frames, runs dry at every block. `audio_queue_depth` checks this.
- **Guard.** If the tap cannot be installed, the queue still works, with a warning, but `AudioQueueStart` returns `kAudioQueueErr_CannotStart` while muted, as an untapped unit does not start.
- **Offline rendering.** `AudioQueueSetOfflineRenderFormat` with a format puts the record in offline mode; the tap then passes audio through untouched and uncounted, since it goes to the guest's buffer, not to a device. `AudioQueueOfflineRender` renders into the host buffer and copies the result into the guest's.
- **Level meters** are the host's, and the host may measure after the tap, so a muted queue can report silence.

### Buffers

A guest `AudioQueueBuffer` is the i386 structure (28 bytes: capacity, data pointer, byte size, user data, description capacity, description pointer, description count) in a guest block that also holds the data and the packet descriptions; each is paired with a host buffer of the same capacity.

- **Enqueue** copies the guest's `mAudioDataByteSize` bytes into the host buffer (output queues). Packet descriptions are 16 bytes on both sides: an explicit array is passed as it is, and for a buffer allocated with descriptions and enqueued with none, the buffer's own descriptions and count are copied, as the header asks.
- **Callbacks.** The output callback maps the host buffer back to the guest's and calls the guest proc with its user data and the guest queue handle, on whatever thread or run loop the host uses. The input callback first copies the recorded bytes, the descriptions (into the buffer's own array when it has room, otherwise a per-queue scratch array) and the start time into guest memory.
- **Dispatch queues.** The `WithDispatchQueue` forms take the guest's queue (converted by `dispatch.c`) and a copy of the guest's block, which a host block invokes.
- **Disposal.** `AudioQueueDispose(queue, true)` frees the guest buffers. With `false` the host keeps playing and calling back, so the buffers stay until the end of the run.

### Everything else

`Prime`, `Stop`, `Pause`, `Flush`, `Reset`, the parameters (`Float32` values as bits), the properties (`'aqcd'`, the current device, is a 4-byte CF handle; everything else is plain data of the same layout), the property listeners (a record per listener, removed by property, proc and user data), timelines (guest handles to records holding the host timeline), the device time calls and `EnqueueBufferWithParameters` (8-byte `AudioQueueParameterEvent`s, trims and start times) forward. As on 10.7.5, `IsRunning` is 1 as soon as `AudioQueueStart` returns, a property buffer that is too small gives `paramErr`, the level meter of a queue without metering is `kAudioQueueErr_InvalidPropertyValue`, and a queue's time never reads negative.

### Input

Input follows the Sound Manager's rule ([`specs/sound-manager.md`](../specs/sound-manager.md#sound-input)): there is no input unless `S32_SOUND_INPUT` asks for one, read when the queue is created.

| `S32_SOUND_INPUT` | `AudioQueueNewInput` |
|---|---|
| unset, empty or `none` (and `default` in headless runs) | `kAudioQueueErr_InvalidDevice` (−66680): the header's "device ... could not be located" |
| `default` | the host's input queue, after the microphone permission check `sound_input.c` makes (`kAudioQueueErr_Permissions` when it is denied) |
| a path to an audio file | an emulated queue that records the file |

The emulated queue needs a linear PCM format (otherwise `kAudioFormatUnsupportedDataFormatError`). The file is read through an `ExtAudioFile` whose client format is the queue's. A runtime thread fills each enqueued buffer to its capacity at the real-time pace of the queue's rate, from the start of the file at the first `AudioQueueStart`, and as a live input would afterwards: time spent paused or stopped is skipped. Past the end of the file it delivers silence. Buffers are delivered on the guest's run loop (`CFRunLoopPerformBlock`), on its dispatch queue, or on the runtime thread, with a start time whose sample time counts frames delivered since the first start. The queue answers `IsRunning` (with listeners, called asynchronously), the device's sample rate and channel count (the file's), `CurrentDevice` (the file's name), `StreamDescription`, level metering (average and peak per channel, and their decibel forms) and the volume parameter (stored). `Stop` forgets the queued buffers and resets the time; `Pause` keeps both. `Prime`, offline rendering and other properties are refused with the header's codes.

## CoreMIDI (`midi.c`)

### Packet lists

The 10.6 header packs `MIDIPacket` to 4 bytes (`timeStamp` at 0, `length` at 8, `data` at 10) and steps with `MIDIPacketNext(pkt) = &pkt->data[pkt->length]`, so guest packets follow each other with no padding. The host's `MIDIPacketNext` aligns each packet to 4 bytes on arm64. Lists are therefore rebuilt in both directions:

- **Guest to host** (`MIDISend`, `MIDIReceived`): the guest list is walked contiguously, checking that each header and its data are mapped, and a host list is written packet by packet with the host's `MIDIPacketNext`, so the packets keep their boundaries and time stamps.
- **Host to guest** (read procs of input ports and virtual destinations): the host list is walked with the host's `MIDIPacketNext` and copied contiguously into a per-reader guest buffer, which the guest proc receives with its refcon and the connection's refcon.
- **`MIDIPacketListInit` and `MIDIPacketListAdd`** work on the guest list itself, since they return pointers into it. `Add` joins its data to the current packet when both have the same time stamp and both begin with a channel message (0x80–0xEF); real-time and system common messages, system exclusive data and running status get a packet of their own, as on 10.7.5 (today's host joins more). An append needs room for the data, a new packet for a 10-byte header and the data, right after the current packet; with no room the result is NULL. A packet may grow past 256 bytes, up to 65535.

### Clients, ports and endpoints

- **Records.** `MIDIClientCreate`, `MIDIInputPortCreate` and `MIDIDestinationCreate` keep a record with the guest proc and refcon and give the host a trampoline. Object references (`MIDIClientRef`, `MIDIPortRef`, `MIDIEndpointRef`) are 32-bit IDs on both sides (pointer-typed in the 10.6 header, `UInt32` on the host) and pass unchanged. `MIDIPortDispose`, `MIDIEndpointDispose` and `MIDIClientDispose` are hand-written to retire the records.
- **Notifications** are rebuilt as the 10.6 structures: a header (8 bytes) for setup, thru and serial-port changes; `MIDIObjectAddRemoveNotification` (24 bytes); `MIDIObjectPropertyChangeNotification` (20 bytes, with the property name as a CF handle; 24 on the host); `MIDIIOErrorNotification` (16 bytes). The guest's `messageSize` is the 10.6 size; the host now reports larger sizes for some (40 for an object added). Other messages, which 10.6 did not have, arrive as a bare header.
- **Refcons** (`MIDIPortConnectSource`'s connection refcon, `MIDIEndpointSetRefCons`/`GetRefCons`) are guest values carried in host pointers and handed back; a host pointer above 4 GB, which the guest cannot have set, reads as NULL.
- **Threads.** Read procs and notifications call the guest on CoreMIDI's threads or the client's run loop; a thread new to guest code gets a 512 KB guest stack.

### Sending and muted runs

`MIDISend`, `MIDIReceived` and `MIDISendSysex` are hand-written, so the generator's muted suppression no longer applies to them; they suppress output themselves:

- **Unmuted:** `MIDISend` and `MIDIReceived` convert the list and forward. `MIDISendSysex` copies the request (24 bytes for the guest, 40 on the host) into a host request whose data points at the guest's bytes; at completion the host's `bytesToSend` and `complete` are copied back and the guest's completion proc is called with the guest's request. Changes the guest makes to the request while it is pending (setting `complete` to abort) are not seen.
- **Muted:** nothing reaches the host's MIDI server. A send to one of the program's own virtual destinations is delivered to that destination's read proc inside the runtime, asynchronously on a serial queue, after the same two conversions; other sends are dropped with `noErr`. `MIDIReceived` is dropped. `MIDISendSysex` delivers the whole message as one packet to an own destination, then marks the request complete (`bytesToSend` 0) and calls the completion proc, asynchronously. This keeps muted runs away from other programs' MIDI while letting tests check the conversions.

### Drivers and setups

- `MIDIDeviceCreate` with a NULL owner forwards (the host refuses it to non-drivers with `paramErr`). With an owner, the owner is a guest driver interface that the host's MIDI server can never call: documented failure.
- `MIDIDriverEnableMonitoring` and `MIDIGetDriverDeviceList` take a driver; no guest driver has a host counterpart, so they answer as the host does for none: `paramErr` and an empty list (0).
- `MIDISetSerialPortOwner` and `MIDISetupInstall` give `unimpErr` (−4) and the four `MIDISetupAdd…`/`Remove…` calls `paramErr` for a device that is not there, as on 10.7.5; none of them changes the machine's MIDI configuration. `MIDIRestart` reaches the host's server only when the program has a window and is not muted, and returns 0 otherwise.

## Speech (`speech.c`)

### Why speech is captured, not played by the host

A host speech channel plays to the device itself, outside any tap, and none of its outputs can be tapped in-process: `kSpeechAudioUnitProperty` and `kSpeechAudioGraphProperty` answer `paramErr` on this host, `kSpeechOutputToFileDescriptorProperty` is ignored (the channel then plays to the device), and the speech-synthesis AudioUnit (`'ttsp'`) runs its channel on its own clock whether or not it is rendered. The one in-process route is `kSpeechOutputToExtAudioFileProperty`: the synthesizer writes into an `ExtAudioFile`, in the speaking process, faster than real time. So every guest channel is a runtime record around one host channel whose output is always such a file:

- **Capture.** Before each utterance the runtime makes an `ExtAudioFile` over `AudioFileInitializeWithCallbacks` (CAF, 32-bit float, mono, 44.1 kHz) whose write callback keeps the header bytes and appends the audio bytes, found after the `'data'` chunk header and its edit count, to the record's sample buffer. The read and size callbacks answer from the same bytes. If the channel's output cannot be set to that file, the call returns `synthNotReady` (−242) and nothing is spoken: a host channel never speaks to the device.
- **Playback.** A runtime output (`audio_output_open`, tap kind `speech`) plays the buffer in real time from the start of the utterance. Its tap measures and captures it and silences it under `S32_MUTE`.
- **Done.** The guest's done callback runs when both the host's done callback has arrived and playback has finished (drained, or stopped), from a runtime queue, once per utterance. Host done callbacks are counted against utterances, so a late one for a stopped utterance cannot end the next. After an utterance, the old file stays alive until the next one replaces it or the channel is disposed, since the host may still hold it. No Speech Synthesis call is made from a runtime thread: such calls wait for the main thread, which a guest polling `SpeechBusy()` in a loop is holding.
- **Busy.** `SpeechBusy` counts the program's channels with an utterance in progress, synthesis or playback; as on 10.7.5 a paused channel is not busy, in the status too, whose `inputBytesLeft` follows the playback. Speaking an empty text ends the utterance in progress. `SpeechBusySystemWide` is the host's count minus the program's synthesizing host channels plus that number. `GetSpeechInfo(soStatus)` and `kSpeechStatusProperty` report busy and paused from the same state.
- **Pausing and stopping.** `PauseSpeechAt` and `StopSpeechAt` with `kImmediate` act on playback at once. `kEndOfWord` and `kEndOfSentence` act at the next run of near-silence in the synthesized audio of at least 20 ms or 150 ms after the playback position (or at the end of what has been synthesized), a decision: the host gives no word positions for file output. The host calls are made too, and their errors (file output answers −241 to pausing) are not returned. `ContinueSpeech` resumes playback. `StopSpeech` ends playback and the host's synthesis. `SpeakBuffer` with `kNoSpeechInterrupt` on a busy channel returns `synthNotReady`; otherwise a new utterance stops the current one, and with `kPreflightThenPause` playback starts paused.
- **Callbacks.** The record installs its own trampolines on the host channel for done, text done, sync, error, phoneme and word, and, when the guest sets them through properties, the CF word and error callbacks; the guest's procs, set with `SetSpeechInfo` (by value, as the header's selectors take them) or with the callback properties (a `CFNumber` of the pointer), are kept in the record. They cannot be read back: `GetSpeechInfo` gives `siUnknownInfoType` (−231) for them, for `soRefCon` and `soCurrentVoice`, and for every selector it does not know, as on 10.7.5. They are called with the guest channel handle and the guest refcon; word positions, sync messages, errors and phoneme codes are words, a CF word range is two words, and a text-done callback's next buffer, length and flags go through guest cells. **Known difference:** with file output the host calls word, phoneme and sync callbacks while it synthesizes, before the audio is heard, so they run ahead of playback; only the done callback waits for it. The host never calls text-done on this host.
- **Direct file output.** When the guest asks for file output itself (`soOutputToFileWithCFURL`, `soOutputToExtAudioFile` with an `audio_toolbox.c` ExtAudioFile handle, or the matching properties), the host channel writes there and the runtime plays nothing; callbacks and done are the host's, done through the same bookkeeping. Setting the target back to NULL returns to captured playback. `soOutputToAudioDevice` chooses the device of the runtime's output (`kAudioOutputUnitProperty_CurrentDevice`, ignored by the default output unit).
- **`SpeakString`** speaks a Pascal (Mac Roman) string on a channel the runtime opens on first use, interrupting what that channel is saying; an empty string stops it.

### No link-time dependency on SpeechSynthesis

`speech.c` reaches every Speech Synthesis function and `kSpeech…` constant through `dlsym` at the first call, as the generated bridges do, and the runtime imports none of them. With the symbols imported directly (even with no speech bridge registered and nothing calling them), Chuzzle died at launch in about a third of runs with `BUG IN CLIENT OF LIBMALLOC: memory corruption of free block` while AppKit built its first window. Bisected: the six new files without `speech.c`, the same files with a filler of `speech.c`'s size, and main all started 16 or more times in a row; `speech.c` with its constants resolved at run time but its functions imported still failed once in 16; with both resolved at run time, 24 of 24 started. Why the imports matter is not known; dyld loads and defers the same images either way.

### Conversions

- `SpeechStatusInfo` and `SpeechErrorInfo` are packed to 2 bytes and hold `long`s: 8 and 14 bytes for the guest, 12 and 22 on the host; they are converted field by field. `SpeechVersionInfo`, `VoiceSpec`, `DelimiterInfo`, `SpeechXtndData`, `Fixed` and `OSType` values have the same layout and pass by pointer.
- `GetVoiceDescription` gives the name and comment in UTF-8 on current macOS (measured on macOS 27: "Amélie", "Tünde"); they are converted to Mac Roman, with `?` for a character it lacks.
- `soPhonemeSymbols` returns a new guest Handle holding the host Handle's bytes (`PhonemeDescriptor` has no pointers).
- `soRefCon` and `kSpeechRefConProperty` are the record's. `soCurrentA5` does nothing. `kSpeechOutputToFileDescriptorProperty` (10.9) is refused with `paramErr`, since it does not keep the channel off the device. `soReset`, `kSpeechResetProperty` and a new voice reinstall the trampolines.
- The 62 CFString constants of the 10.6 header (`kSpeechRateProperty`, `kSpeechStatusOutputBusy`, the dictionary keys and the rest) are guest data symbols holding immortal handles of the host constants, so guest code can pass and compare them.
- `SpeechManagerVersion` returns the host's `NumVersion` in `eax`; this host answers 0.0.0.0, which the test records (see [Conflicts](#conflicts)).
- **One channel model.** Every call taking a `SpeechChannel` takes the runtime record. The CF work had registered `SpeakText`, `SpeakBuffer`, `SpeakCFString` and `CopyPhonemesFromText` over host-channel handles, with muted runs silent but unheard speech uncaptured; those registrations were removed when main was merged, so only these remain. No generated entry takes a channel, and the speech UPPs call guest code with the guest's handle.
- `SpeakText` and `SpeakBuffer` pass the guest's text in place: the host reads guest memory, which stays valid as long as the guest keeps it, as the header requires. `CopyPhonemesFromText` and `UseSpeechDictionary` take the channel record and forward to its host channel; the Apple events work's `TextToPhonemes` and `UseDictionary` (`misc_more.c`) are built on them by name. A NULL or unknown channel gives `paramErr`, as the host answers for a NULL channel, so `tests/guest/misc_more.expected` now records −50 where it recorded `noSynthFound` before these bridges existed.

## Tests

| Test | Covers | Expected values |
|---|---|---|
| `audio_files_more.c` | AudioFile creation by URL and FSRef, writes, user data, callbacks; ExtAudioFile creation and asynchronous writes; AudioFileStream callbacks and translations; `GetNameFromSoundBank`; the movie file component, including the converted deprecated calls; CAShow; CAClock listeners and bar/beat time; AudioServices; OpenAL proc addresses | the program built natively, with guest sizes and the converted deprecated component calls (see the test's header) |
| `au_listeners.c` | parameter and event listeners on a run loop and on dispatch queues, `AUParameterSet` and the notify calls, real property-change events from the unit, and the value utilities, on a multichannel mixer | the program built natively |
| `audio_queue.c` | output queues in offline mode on a run loop and a dispatch queue: buffers, volume, listeners, timelines, properties, trimming, IMA4 packets with descriptions; a queue played through the device, muted; input queues with no device and fed by a file | the program built natively for the offline part (with the 4-byte CF property); the capture statistics and the file's samples for the guest-only part |
| `midi_more.c` | packet-list building, client notifications, a virtual destination and source, an input port, `MIDISend` of short and 300-byte packets and `MIDISendSysex` to the program's own destination, refcons, devices; guest-only: the 10.6 packet layout, `MIDIReceived` muted, the documented failures | the program built natively (CoreMIDI delivers to the destination there; the runtime loops back when muted); the 10.6 header for the layout |
| `speech_channels.c` | channel settings, the 32-bit info structures, properties and constants, refcons and callbacks, phonemes, dictionaries, speech to a file at volume 0; guest-only: speech through the tap, muted, with the done callback after playback, `SpeechBusy`, pausing, stopping at a word, `kNoSpeechInterrupt`, `SpeakText`, `SpeakString` | the program built natively, with the guest structure sizes and the runtime's refcon and callback read-back; SpeechSynthesis.h and the capture statistics for the guest-only part |
| `audio_units_more.c` | AUGraph connections and subgraphs; MusicDevice on the DLS synth, rendered offline; `CanDo`; IMA4 decoding and encoding with `AudioCodec`; `AudioHardwareService`; `AudioDeviceRead`; the synth played through a muted graph | the program built natively, with the guest sizes of CF and `AudioFormatInfo` properties; capture statistics show rendered audio and a silent device |

## Documented failures

| Function or property | Result | Reason |
|---|---|---|
| `MIDISetSerialPortOwner`, `MIDISetupInstall` | `unimpErr` (−4) | what 10.7.5 answers |
| `MIDISetupAddDevice`, `MIDISetupAddExternalDevice`, `MIDISetupRemoveDevice`, `MIDISetupRemoveExternalDevice` | `paramErr` (−50) | they would change the machine's MIDI setup; 10.7.5 gives this for a device that is not there |
| `MIDIDeviceCreate` with a non-NULL owner | `paramErr` (−50) | the owner is a guest MIDI driver, which the host's MIDI server cannot load or call |
| `AudioFileComponentGetGlobalInfo`/`…Size` with `kAudioFileComponent_FastDispatchTable` | `kAudioFileUnsupportedPropertyError` (`'pty?'`) | the value is a table of host function pointers, which a guest cannot call; the host's movie component refuses it as well |

## Conflicts

- **`SpeechManagerVersion`** returns 0.0.0.0 on this host. The documentation says it returns the installed version; the bridge forwards the host's value.
- **Speech callbacks on this host** run while synthesizing to a file, not while the audio plays; `TextToPhonemes`, `CopyPhonemesFromText` and `UseSpeechDictionary` answer `paramErr` for the voices of this host, where 10.7.5 answers them.
- **CoreMIDI notification sizes.** The host reports 40 bytes for `kMIDIMsgObjectAdded`; the 10.6 structure, which the guest receives, is 24.
- **AudioQueue offline mode.** Buffers enqueued before `AudioQueueSetOfflineRenderFormat` render as silence on this host; the test sets the format first.

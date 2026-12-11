Place prebuilt 32-bit (armeabi-v7a) shared libraries here to enable full FluidSynth MIDI playback and PulseAudio:
- libc++_shared.so
- libFLAC.so
- libfluidsynth.so
- libfluidsynth-assetloader.so
- libgio-2.0.so
- libglib-2.0.so
- libgmodule-2.0.so
- libgobject-2.0.so
- libgthread-2.0.so
- libinstpatch-1.0.so
- liboboe.so
- libogg.so
- libopus.so
- libpcre.so
- libpcreposix.so
- libpulseaudio.so
- libpulsecommon-13.0.so
- libpulsecore-13.0.so
- libpulse.so
- libsndfile.so
- libvorbisenc.so
- libvorbisfile.so
- libvorbis.so

Note: midihandler/CMakeLists.txt automatically builds a clean JNI stub when libfluidsynth.so is not present in this folder, so Gradle/CMake compiles cleanly for armeabi-v7a out of the box.

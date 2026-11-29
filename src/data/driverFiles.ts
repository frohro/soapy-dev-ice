import soapyHpp from '../../Soapy-Dev-iCE/Soapy2026SDR.hpp?raw';
import streamingCpp from '../../Soapy-Dev-iCE/Streaming.cpp?raw';
import settingsCpp from '../../Soapy-Dev-iCE/Settings.cpp?raw';
import registrationCpp from '../../Soapy-Dev-iCE/Registration.cpp?raw';
import audioImplHpp from '../../Soapy-Dev-iCE/AudioImpl.hpp?raw';
import serialPortHpp from '../../Soapy-Dev-iCE/SerialPort.hpp?raw';
import serialPortCpp from '../../Soapy-Dev-iCE/SerialPort.cpp?raw';
import cmakeLists from '../../Soapy-Dev-iCE/CMakeLists.txt?raw';
import testDriverPy from '../../Soapy-Dev-iCE/test_driver.py?raw';
import readmeMd from '../../Soapy-Dev-iCE/README.md?raw';

export interface DriverFileSpec {
  name: string;
  role: string;
  changed: boolean;
  summary: string;
  content: string;
  executable?: boolean;
}

export const DRIVER_FILES: DriverFileSpec[] = [
  {
    name: 'Soapy2026SDR.hpp',
    role: 'Device class header',
    changed: true,
    summary:
      'Adds getFullDuplex, writeStream, readStreamStatus, StreamHandle, TX ring buffer, 16-bit UAC1 state, _serialMutex/_audioMutex, and configurable TX CDC controls.',
    content: soapyHpp,
  },
  {
    name: 'Streaming.cpp',
    role: 'miniaudio full-duplex I/Q & SoapySDR streams',
    changed: true,
    summary:
      'Switches DDC/DUC audio to ma_device_type_duplex with ma_format_s16 (S16_LE), independent RX/TX stream refcounting, zero-fill on TX idle/underrun, writeStream backpressure, and 24-bit capture fallback.',
    content: streamingCpp,
  },
  {
    name: 'Settings.cpp',
    role: 'CDC control, tuning, gain & sample rate',
    changed: true,
    summary:
      'Exposes 1 TX channel, TX digital drive gain (-60 to 0 dB), TXFREQ tuning with automatic fallback to shared FREQ, thread-safe CDC locking, and configurable PTT assertions.',
    content: settingsCpp,
  },
  {
    name: 'Registration.cpp',
    role: 'USB VID:PID discovery & factory',
    changed: true,
    summary:
      'Recognizes DUC/DUPLEX firmware modes alongside DDC during serial enumeration.',
    content: registrationCpp,
  },
  {
    name: 'test_driver.py',
    role: 'Python verification suite',
    changed: true,
    summary:
      'Adds --mode rx, --mode tx, and simultaneous --mode duplex complex tone + FFT verification.',
    content: testDriverPy,
    executable: true,
  },
  {
    name: 'README.md',
    role: 'Driver documentation',
    changed: true,
    summary:
      'Documents 16-bit UAC1 full-duplex streaming, CDC TX/PTT arguments, and duplex verification.',
    content: readmeMd,
  },
  {
    name: 'AudioImpl.hpp',
    role: 'miniaudio handle wrapper',
    changed: true,
    summary:
      'Clarifies inclusion scope for Settings.cpp sample-rate audio device restart.',
    content: audioImplHpp,
  },
  {
    name: 'CMakeLists.txt',
    role: 'CMake build definition',
    changed: false,
    summary: 'Unchanged build targets; compiles cleanly with C++14 and SoapySDR >= 0.8.',
    content: cmakeLists,
  },
  {
    name: 'SerialPort.hpp',
    role: 'CDC serial header',
    changed: false,
    summary: 'Unchanged cross-platform serial interface (protected externally by _serialMutex).',
    content: serialPortHpp,
  },
  {
    name: 'SerialPort.cpp',
    role: 'CDC serial implementation',
    changed: false,
    summary: 'Unchanged POSIX termios / Win32 COMMAPI serial driver.',
    content: serialPortCpp,
  },
];

import React, { useEffect, useMemo, useState } from 'react';
import { Check, Copy, Download, FileCode, Terminal, ArrowLeftRight } from 'lucide-react';
import { DRIVER_FILES, DriverFileSpec } from './data/driverFiles';
import { buildTarBlob } from './utils/tarBuilder';
import { computeLineDiff, parseBundleText } from './utils/diff';

type ActiveView = 'overview' | 'source' | 'configurator' | 'build';
type CodeViewMode = 'source' | 'diff';

export default function App() {
  const [activeView, setActiveView] = useState<ActiveView>('overview');
  const [selectedFile, setSelectedFile] = useState<string>('Streaming.cpp');
  const [codeMode, setCodeMode] = useState<CodeViewMode>('diff');
  const [originalFiles, setOriginalFiles] = useState<Record<string, string>>({});
  const [bundleLoading, setBundleLoading] = useState<boolean>(true);
  const [bundleError, setBundleError] = useState<string | null>(null);
  const [copiedId, setCopiedId] = useState<string | null>(null);

  // CDC & UAC1 Configurator state
  const [audioBits, setAudioBits] = useState<'16' | '24'>('16');
  const [sampleRate, setSampleRate] = useState<'48000' | '96000'>('48000');
  const [rxFreqMhz, setRxFreqMhz] = useState<string>('7.100');
  const [txFreqMhz, setTxFreqMhz] = useState<string>('7.100');
  const [txFreqCmd, setTxFreqCmd] = useState<'TXFREQ' | 'FREQ'>('TXFREQ');
  const [pttCmd, setPttCmd] = useState<'TX' | 'PTT' | 'TR' | 'TR_INV' | 'NONE'>('TX');
  const [txGainDb, setTxGainDb] = useState<number>(-6);

  useEffect(() => {
    let cancelled = false;
    fetch('/assets/aistudio/ai_bundle_ab363998.txt')
      .then((res) => {
        if (!res.ok) throw new Error(`HTTP ${res.status}`);
        return res.text();
      })
      .then((text) => {
        if (!cancelled) {
          setOriginalFiles(parseBundleText(text));
          setBundleLoading(false);
        }
      })
      .catch((err) => {
        if (!cancelled) {
          setBundleError(err instanceof Error ? err.message : 'Unable to load original bundle');
          setBundleLoading(false);
        }
      });
    return () => {
      cancelled = true;
    };
  }, []);

  const currentFile: DriverFileSpec = useMemo(() => {
    return DRIVER_FILES.find((f) => f.name === selectedFile) ?? DRIVER_FILES[0];
  }, [selectedFile]);

  const diffResult = useMemo(() => {
    const orig = originalFiles[currentFile.name];
    if (orig === undefined) return null;
    return computeLineDiff(orig, currentFile.content);
  }, [originalFiles, currentFile]);

  const handleCopy = async (id: string, text: string) => {
    try {
      await navigator.clipboard.writeText(text);
      setCopiedId(id);
      setTimeout(() => setCopiedId((prev) => (prev === id ? null : prev)), 1800);
    } catch {
      // Clipboard fallback ignored if blocked by browser policy
    }
  };

  const handleDownloadSingle = (file: DriverFileSpec) => {
    const blob = new Blob([file.content], { type: 'text/plain;charset=utf-8' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = file.name;
    a.click();
    URL.revokeObjectURL(url);
  };

  const handleDownloadTar = () => {
    const entries = DRIVER_FILES.map((f) => ({
      path: `Soapy-Dev-iCE/${f.name}`,
      content: f.content,
      mode: f.executable ? 0o755 : 0o644,
    }));
    const blob = buildTarBlob(entries);
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = 'Soapy-Dev-iCE-duplex.tar';
    a.click();
    URL.revokeObjectURL(url);
  };

  const rxHz = Math.round((parseFloat(rxFreqMhz) || 7.1) * 1e6);
  const txHz = Math.round((parseFloat(txFreqMhz) || 7.1) * 1e6);
  const txScale = txGainDb <= -60 ? 0 : Math.pow(10, txGainDb / 20);

  const deviceArgsString = useMemo(() => {
    const parts = ['driver=2026sdr'];
    if (audioBits !== '16') parts.push(`audio_bits=${audioBits}`);
    if (txFreqCmd !== 'TXFREQ') parts.push(`tx_freq_cmd=${txFreqCmd}`);
    if (pttCmd !== 'TX') parts.push(`ptt_cmd=${pttCmd}`);
    return parts.join(',');
  }, [audioBits, txFreqCmd, pttCmd]);

  const cdcTranscript = useMemo(() => {
    const lines: Array<{ phase: string; host: string; device: string; note: string }> = [
      { phase: 'Init', host: 'VER / XTAL / MODE', device: 'VER,DDC... / 30720000 / MODE,DDC', note: 'Detects DDC/DUC board, defaults to 16-bit UAC1 duplex' },
      { phase: 'Init', host: `RATE,${sampleRate}`, device: 'OK', note: 'Configures shared UAC1 capture + playback rate' },
      { phase: 'Init', host: 'PGA,0', device: 'OK', note: 'Sets RX front-end attenuator to +40 dB nominal' },
      { phase: 'Init', host: 'REF,0', device: 'OK', note: 'Routes SDR_ANT to RX path' },
      { phase: 'Tune RX', host: `FREQ,${rxHz}`, device: `${rxHz} / OK`, note: 'Programs FPGA DDC NCO phase increment' },
      {
        phase: 'Tune TX',
        host: `${txFreqCmd},${txHz}`,
        device: txFreqCmd === 'TXFREQ' ? `${txHz} / OK (or ERR → fallback FREQ)` : `${txHz} / OK`,
        note: txFreqCmd === 'TXFREQ'
          ? 'Programs DUC NCO; auto-falls back to FREQ if firmware shares one NCO'
          : 'Tunes shared DDC/DUC NCO directly via FREQ',
      },
    ];

    if (pttCmd === 'NONE') {
      lines.push({
        phase: 'TX Start',
        host: '(no CDC command)',
        device: 'UAC1 S16_LE playback active',
        note: 'Firmware keys TX automatically or runs continuous full-duplex',
      });
    } else {
      const cmdOn = pttCmd === 'TR_INV' ? 'TR,0' : `${pttCmd},1`;
      const cmdOff = pttCmd === 'TR_INV' ? 'TR,1' : `${pttCmd},0`;
      lines.push({
        phase: 'TX Start',
        host: cmdOn,
        device: 'OK (auto-disables if ERR)',
        note: 'Emitted inside activateStream(SOAPY_SDR_TX)',
      });
      lines.push({
        phase: 'TX Stop',
        host: cmdOff,
        device: 'OK',
        note: 'Emitted inside deactivateStream(SOAPY_SDR_TX); output zero-filled',
      });
    }
    return lines;
  }, [sampleRate, rxHz, txHz, txFreqCmd, pttCmd]);

  const modifiedCount = DRIVER_FILES.filter((f) => f.changed).length;

  return (
    <div className="min-h-screen bg-slate-50 text-slate-900 flex flex-col">
      {/* Three-Zone Top Bar */}
      <header className="bg-white border-b border-slate-200 sticky top-0 z-20">
        <div className="max-w-7xl mx-auto px-6 h-16 flex items-center justify-between gap-8">
          <button
            type="button"
            onClick={() => setActiveView('overview')}
            className="text-lg font-bold tracking-tight text-slate-900 whitespace-nowrap shrink-0 cursor-pointer focus-visible:outline-2 focus-visible:outline-blue-700 rounded"
          >
            Pico Dev-iCE Driver
          </button>

          <nav className="flex items-center gap-6 text-sm font-medium text-slate-600 overflow-x-auto">
            {(
              [
                ['overview', 'Overview'],
                ['source', 'Source & Diff'],
                ['configurator', 'CDC Configurator'],
                ['build', 'Build & Test'],
              ] as Array<[ActiveView, string]>
            ).map(([id, label]) => (
              <button
                key={id}
                type="button"
                onClick={() => setActiveView(id)}
                className={`py-1.5 border-b-2 transition-colors whitespace-nowrap shrink-0 cursor-pointer focus-visible:outline-2 focus-visible:outline-blue-700 ${
                  activeView === id
                    ? 'border-blue-700 text-slate-900 font-semibold'
                    : 'border-transparent text-slate-600 hover:text-slate-900'
                }`}
              >
                {label}
              </button>
            ))}
          </nav>

          <div className="shrink-0">
            <button
              type="button"
              onClick={handleDownloadTar}
              className="inline-flex items-center gap-2 px-4 py-2 text-sm font-semibold text-white bg-blue-700 hover:bg-blue-800 rounded-lg transition-colors whitespace-nowrap shrink-0 cursor-pointer focus-visible:outline-2 focus-visible:outline-offset-2 focus-visible:outline-blue-700"
            >
              <Download className="w-4 h-4" />
              <span>Download Driver (.tar)</span>
            </button>
          </div>
        </div>
      </header>

      <main className="flex-1 max-w-7xl w-full mx-auto px-6 py-8">
        {activeView === 'overview' && (
          <div className="space-y-8">
            {/* Hero Summary */}
            <section className="bg-white border border-slate-200 rounded-xl p-8">
              <div className="flex flex-col lg:flex-row lg:items-start lg:justify-between gap-6">
                <div className="max-w-3xl space-y-3">
                  <div className="flex flex-wrap items-center gap-2 text-xs text-slate-500">
                    <span>SoapySDR 0.8 Module</span>
                    <span aria-hidden="true">·</span>
                    <span>16-bit UAC1 Full-Duplex</span>
                    <span aria-hidden="true">·</span>
                    <span>USB CDC Control</span>
                    <span aria-hidden="true">·</span>
                    <span className="tabular-nums">{modifiedCount} modified files</span>
                  </div>
                  <h1 className="text-3xl font-bold tracking-tight text-slate-900 text-balance">
                    Full-Duplex RX &amp; TX Support for Pico Dev-iCE
                  </h1>
                  <p className="text-base text-slate-600 leading-relaxed">
                    Your SoapySDR driver has been upgraded from 24-bit capture-only RX to simultaneous
                    16-bit UAC1 RX/TX streaming with independent ring buffers, thread-safe CDC command
                    serialization, TX digital drive scaling, and graceful fallbacks for shared-NCO or
                    auto-keying firmware.
                  </p>
                </div>
                <div className="flex items-center gap-3 shrink-0">
                  <button
                    type="button"
                    onClick={() => {
                      setSelectedFile('Streaming.cpp');
                      setCodeMode('diff');
                      setActiveView('source');
                    }}
                    className="inline-flex items-center gap-2 px-4 py-2.5 text-sm font-semibold text-slate-900 bg-slate-100 hover:bg-slate-200 rounded-lg transition-colors whitespace-nowrap shrink-0 cursor-pointer"
                  >
                    <FileCode className="w-4 h-4" />
                    <span>Inspect Code Diffs</span>
                  </button>
                </div>
              </div>

              {/* Architecture Signal Flow Diagram */}
              <div className="mt-8 pt-8 border-t border-slate-200">
                <h2 className="text-sm font-semibold text-slate-900 mb-4">
                  Full-Duplex Data &amp; Control Signal Flow
                </h2>
                <div className="bg-slate-50 border border-slate-200 rounded-lg p-5 overflow-x-auto">
                  <svg
                    viewBox="0 0 980 220"
                    className="w-full min-w-[760px] h-auto"
                    role="img"
                    aria-label="Full-duplex RX and TX architecture diagram between SoapySDR, miniaudio, USB UAC1, CDC serial, and RP2040/iCE40UP5K"
                  >
                    {/* Host App */}
                    <rect x="16" y="20" width="180" height="72" rx="8" fill="#ffffff" stroke="#cbd5e1" strokeWidth="1.5" />
                    <text x="106" y="48" textAnchor="middle" fill="#0f172a" fontSize="13" fontWeight="600">SoapySDR App</text>
                    <text x="106" y="68" textAnchor="middle" fill="#475569" fontSize="11">readStream() RX CF32/CS16</text>

                    <rect x="16" y="124" width="180" height="72" rx="8" fill="#ffffff" stroke="#cbd5e1" strokeWidth="1.5" />
                    <text x="106" y="152" textAnchor="middle" fill="#0f172a" fontSize="13" fontWeight="600">SoapySDR App</text>
                    <text x="106" y="172" textAnchor="middle" fill="#475569" fontSize="11">writeStream() TX CF32/CS16</text>

                    {/* Ring Buffers */}
                    <rect x="240" y="20" width="180" height="72" rx="8" fill="#ffffff" stroke="#cbd5e1" strokeWidth="1.5" />
                    <text x="330" y="48" textAnchor="middle" fill="#0f172a" fontSize="13" fontWeight="600">_rxRing (131k frames)</text>
                    <text x="330" y="68" textAnchor="middle" fill="#475569" fontSize="11">Mutex + CondVar · Overflow</text>

                    <rect x="240" y="124" width="180" height="72" rx="8" fill="#ffffff" stroke="#cbd5e1" strokeWidth="1.5" />
                    <text x="330" y="152" textAnchor="middle" fill="#0f172a" fontSize="13" fontWeight="600">_txRing (16k frames)</text>
                    <text x="330" y="172" textAnchor="middle" fill="#475569" fontSize="11">Gain Scale · Zero-Fill Idle</text>

                    {/* miniaudio Duplex */}
                    <rect x="466" y="20" width="210" height="176" rx="8" fill="#eff6ff" stroke="#1d4ed8" strokeWidth="1.5" />
                    <text x="571" y="54" textAnchor="middle" fill="#1e3a8a" fontSize="13" fontWeight="700">miniaudio Duplex</text>
                    <text x="571" y="76" textAnchor="middle" fill="#1e40af" fontSize="11">ma_device_type_duplex</text>
                    <text x="571" y="96" textAnchor="middle" fill="#1e40af" fontSize="11">S16_LE · 2ch (I/Q) · 48/96 kHz</text>
                    <line x1="486" y1="114" x2="656" y2="114" stroke="#bfdbfe" strokeWidth="1" />
                    <text x="571" y="138" textAnchor="middle" fill="#0f172a" fontSize="12" fontWeight="600">CDC Serial (_serialMutex)</text>
                    <text x="571" y="158" textAnchor="middle" fill="#334155" fontSize="11">FREQ / TXFREQ / TX,1 / PGA</text>
                    <text x="571" y="176" textAnchor="middle" fill="#334155" fontSize="11">RATE / REF / FPGA</text>

                    {/* Hardware */}
                    <rect x="724" y="20" width="240" height="176" rx="8" fill="#ffffff" stroke="#cbd5e1" strokeWidth="1.5" />
                    <text x="844" y="52" textAnchor="middle" fill="#0f172a" fontSize="13" fontWeight="700">Pico Dev-iCE Board</text>
                    <text x="844" y="76" textAnchor="middle" fill="#475569" fontSize="11">RP2040 USB UAC1 + CDC</text>
                    <text x="844" y="96" textAnchor="middle" fill="#475569" fontSize="11">Full-Duplex I2S (BCK / WS)</text>
                    <text x="844" y="124" textAnchor="middle" fill="#0f172a" fontSize="12" fontWeight="600">iCE40UP5K FPGA</text>
                    <text x="844" y="144" textAnchor="middle" fill="#475569" fontSize="11">30.72 MHz DDC + DUC NCO</text>
                    <text x="844" y="164" textAnchor="middle" fill="#475569" fontSize="11">MS9280 ADC (RX) · MS9708 DAC (TX)</text>

                    {/* Arrows */}
                    <path d="M 240 56 L 196 56" stroke="#0f172a" strokeWidth="1.5" markerEnd="url(#arrow)" />
                    <path d="M 466 56 L 420 56" stroke="#0f172a" strokeWidth="1.5" markerEnd="url(#arrow)" />
                    <path d="M 724 60 L 676 60" stroke="#0f172a" strokeWidth="1.5" markerEnd="url(#arrow)" />

                    <path d="M 196 160 L 240 160" stroke="#1d4ed8" strokeWidth="1.5" markerEnd="url(#arrowBlue)" />
                    <path d="M 420 160 L 466 160" stroke="#1d4ed8" strokeWidth="1.5" markerEnd="url(#arrowBlue)" />
                    <path d="M 676 154 L 724 154" stroke="#1d4ed8" strokeWidth="1.5" markerEnd="url(#arrowBlue)" />

                    <defs>
                      <marker id="arrow" markerWidth="8" markerHeight="8" refX="6" refY="4" orient="auto">
                        <path d="M 0 1 L 7 4 L 0 7 z" fill="#0f172a" />
                      </marker>
                      <marker id="arrowBlue" markerWidth="8" markerHeight="8" refX="6" refY="4" orient="auto">
                        <path d="M 0 1 L 7 4 L 0 7 z" fill="#1d4ed8" />
                      </marker>
                    </defs>
                  </svg>
                </div>
              </div>
            </section>

            {/* Comparison Table */}
            <section className="bg-white border border-slate-200 rounded-xl overflow-hidden">
              <div className="px-6 py-4 border-b border-slate-200 flex items-center justify-between">
                <h2 className="text-base font-semibold text-slate-900">
                  Driver Migration Summary
                </h2>
                <span className="text-xs text-slate-500">
                  Original RX-only vs. Full-Duplex RX/TX
                </span>
              </div>
              <div className="overflow-x-auto">
                <table className="w-full text-sm text-left border-collapse">
                  <thead>
                    <tr className="bg-slate-50 border-b border-slate-200 text-xs font-semibold text-slate-600">
                      <th className="py-3 px-6">Subsystem</th>
                      <th className="py-3 px-6">Original RX Driver</th>
                      <th className="py-3 px-6">Updated Full-Duplex Driver</th>
                    </tr>
                  </thead>
                  <tbody className="divide-y divide-slate-200">
                    <tr className="hover:bg-slate-50/70">
                      <td className="py-3.5 px-6 font-medium text-slate-900">UAC1 Sample Format</td>
                      <td className="py-3.5 px-6 font-mono text-xs text-slate-600">ma_format_s24 (S24_3LE, 6 B/frame)</td>
                      <td className="py-3.5 px-6 font-mono text-xs text-slate-900">ma_format_s16 (S16_LE, 4 B/frame) with S24 fallback</td>
                    </tr>
                    <tr className="hover:bg-slate-50/70">
                      <td className="py-3.5 px-6 font-medium text-slate-900">miniaudio Device Mode</td>
                      <td className="py-3.5 px-6 font-mono text-xs text-slate-600">ma_device_type_capture</td>
                      <td className="py-3.5 px-6 font-mono text-xs text-slate-900">ma_device_type_duplex (simultaneous RX + TX)</td>
                    </tr>
                    <tr className="hover:bg-slate-50/70">
                      <td className="py-3.5 px-6 font-medium text-slate-900">SoapySDR Channels</td>
                      <td className="py-3.5 px-6 font-mono text-xs text-slate-600 tabular-nums">RX: 1 · TX: 0</td>
                      <td className="py-3.5 px-6 font-mono text-xs text-slate-900 tabular-nums">RX: 1 · TX: 1 · getFullDuplex() = true</td>
                    </tr>
                    <tr className="hover:bg-slate-50/70">
                      <td className="py-3.5 px-6 font-medium text-slate-900">Native Stream Format</td>
                      <td className="py-3.5 px-6 font-mono text-xs text-slate-600">CF32 (fullScale 1.0)</td>
                      <td className="py-3.5 px-6 font-mono text-xs text-slate-900">CS16 (fullScale 32768.0) + CF32 conversion</td>
                    </tr>
                    <tr className="hover:bg-slate-50/70">
                      <td className="py-3.5 px-6 font-medium text-slate-900">Stream Lifecycle</td>
                      <td className="py-3.5 px-6 text-slate-600">Single static STREAM_TOKEN</td>
                      <td className="py-3.5 px-6 text-slate-900">Per-direction StreamHandle with shared device refcounting</td>
                    </tr>
                    <tr className="hover:bg-slate-50/70">
                      <td className="py-3.5 px-6 font-medium text-slate-900">TX Buffering &amp; Idle Safety</td>
                      <td className="py-3.5 px-6 text-slate-600">None</td>
                      <td className="py-3.5 px-6 text-slate-900">16,384-frame _txRing with writeStream() blocking &amp; zero-fill on idle/underrun</td>
                    </tr>
                    <tr className="hover:bg-slate-50/70">
                      <td className="py-3.5 px-6 font-medium text-slate-900">TX Gain Control</td>
                      <td className="py-3.5 px-6 text-slate-600">RX PGA only (-15 to +40 dB)</td>
                      <td className="py-3.5 px-6 text-slate-900">RX PGA + TX digital drive scale (-60 to 0 dB)</td>
                    </tr>
                    <tr className="hover:bg-slate-50/70">
                      <td className="py-3.5 px-6 font-medium text-slate-900">CDC Concurrency &amp; TX Tuning</td>
                      <td className="py-3.5 px-6 text-slate-600">Unlocked serial calls, RX FREQ only</td>
                      <td className="py-3.5 px-6 text-slate-900">_serialMutex, TXFREQ with FREQ fallback, configurable ptt_cmd</td>
                    </tr>
                  </tbody>
                </table>
              </div>
            </section>

            {/* Firmware CDC Alignment Note */}
            <section className="bg-white border border-slate-200 rounded-xl p-6 space-y-4">
              <div className="flex items-center justify-between gap-4">
                <h2 className="text-base font-semibold text-slate-900">
                  Firmware CDC Command Compatibility
                </h2>
                <button
                  type="button"
                  onClick={() => setActiveView('configurator')}
                  className="inline-flex items-center gap-1.5 text-sm font-medium text-blue-700 hover:text-blue-800 cursor-pointer whitespace-nowrap shrink-0"
                >
                  <ArrowLeftRight className="w-4 h-4" />
                  <span>Open CDC Configurator</span>
                </button>
              </div>
              <p className="text-sm text-slate-600 leading-relaxed">
                Because your updated RP2040 full-duplex firmware source was not included in the bundle,
                the driver is built to adapt cleanly at runtime without recompiling:
              </p>
              <div className="grid grid-cols-1 md:grid-cols-3 gap-6 pt-2">
                <div className="space-y-1.5">
                  <h3 className="text-sm font-semibold text-slate-900">TX Frequency Command</h3>
                  <p className="text-sm text-slate-600 leading-relaxed">
                    Defaults to sending <code className="text-xs bg-slate-100 px-1.5 py-0.5 rounded">TXFREQ,&lt;hz&gt;</code> on
                    TX tune. If the firmware replies <code className="text-xs bg-slate-100 px-1.5 py-0.5 rounded">ERR</code>,
                    it automatically falls back to shared <code className="text-xs bg-slate-100 px-1.5 py-0.5 rounded">FREQ,&lt;hz&gt;</code>.
                  </p>
                </div>
                <div className="space-y-1.5">
                  <h3 className="text-sm font-semibold text-slate-900">PTT / T/R Switch (GPIO 28)</h3>
                  <p className="text-sm text-slate-600 leading-relaxed">
                    Defaults to <code className="text-xs bg-slate-100 px-1.5 py-0.5 rounded">TX,1</code> / <code className="text-xs bg-slate-100 px-1.5 py-0.5 rounded">TX,0</code> on
                    TX stream start/stop, and auto-disables if rejected. Override via <code className="text-xs bg-slate-100 px-1.5 py-0.5 rounded">ptt_cmd=PTT|TR|TR_INV|NONE</code>.
                  </p>
                </div>
                <div className="space-y-1.5">
                  <h3 className="text-sm font-semibold text-slate-900">16-bit vs 24-bit UAC1</h3>
                  <p className="text-sm text-slate-600 leading-relaxed">
                    DDC/DUC firmware opens <code className="text-xs bg-slate-100 px-1.5 py-0.5 rounded">ma_format_s16</code> duplex
                    by default. If duplex fails (e.g., RX-only firmware), it falls back to capture-only and 24-bit automatically.
                  </p>
                </div>
              </div>
            </section>
          </div>
        )}

        {activeView === 'source' && (
          <div className="grid grid-cols-1 lg:grid-cols-[260px_1fr] gap-6 items-start">
            {/* Sidebar File List */}
            <aside className="bg-white border border-slate-200 rounded-xl overflow-hidden">
              <div className="px-4 py-3 border-b border-slate-200 flex items-center justify-between">
                <span className="text-xs font-semibold text-slate-700">Soapy-Dev-iCE</span>
                <span className="text-xs text-slate-500 tabular-nums">{DRIVER_FILES.length} files</span>
              </div>
              <div className="divide-y divide-slate-100">
                {DRIVER_FILES.map((file) => {
                  const isSelected = file.name === currentFile.name;
                  const lineCount = file.content.split('\n').length;
                  return (
                    <button
                      key={file.name}
                      type="button"
                      onClick={() => setSelectedFile(file.name)}
                      className={`w-full text-left px-4 py-3 transition-colors cursor-pointer focus-visible:outline-2 focus-visible:outline-blue-700 ${
                        isSelected ? 'bg-blue-50/70' : 'hover:bg-slate-50'
                      }`}
                    >
                      <div className="flex items-center justify-between gap-2">
                        <span
                          className={`font-mono text-xs truncate ${
                            isSelected ? 'font-semibold text-blue-800' : 'font-medium text-slate-900'
                          }`}
                        >
                          {file.name}
                        </span>
                        <span className="text-xs text-slate-500 tabular-nums shrink-0">{lineCount}L</span>
                      </div>
                      <div className="mt-1 flex items-center gap-1.5 text-xs text-slate-500">
                        <span className={file.changed ? 'text-blue-700 font-medium' : 'text-slate-500'}>
                          {file.changed ? 'Updated' : 'Unchanged'}
                        </span>
                        <span aria-hidden="true">·</span>
                        <span className="truncate">{file.role}</span>
                      </div>
                    </button>
                  );
                })}
              </div>
            </aside>

            {/* Code & Diff Pane */}
            <section className="bg-white border border-slate-200 rounded-xl overflow-hidden min-w-0">
              <div className="px-6 py-4 border-b border-slate-200 flex flex-wrap items-center justify-between gap-4">
                <div className="min-w-0">
                  <div className="flex items-center gap-2 text-xs text-slate-500">
                    <span>{currentFile.role}</span>
                    {diffResult && (
                      <>
                        <span aria-hidden="true">·</span>
                        <span className="text-emerald-700 font-mono tabular-nums">+{diffResult.additions}</span>
                        <span className="text-rose-700 font-mono tabular-nums">-{diffResult.deletions}</span>
                      </>
                    )}
                  </div>
                  <h2 className="text-base font-semibold text-slate-900 font-mono truncate">
                    {currentFile.name}
                  </h2>
                  <p className="text-xs text-slate-600 mt-1">{currentFile.summary}</p>
                </div>

                <div className="flex items-center gap-2 shrink-0">
                  <div className="flex items-center gap-1 p-1 bg-slate-100 rounded-lg">
                    <button
                      type="button"
                      onClick={() => setCodeMode('diff')}
                      className={`px-3 py-1.5 text-xs font-medium rounded-md transition-colors whitespace-nowrap shrink-0 cursor-pointer ${
                        codeMode === 'diff'
                          ? 'bg-white text-slate-900 shadow-sm'
                          : 'text-slate-600 hover:text-slate-900'
                      }`}
                    >
                      Diff vs Original
                    </button>
                    <button
                      type="button"
                      onClick={() => setCodeMode('source')}
                      className={`px-3 py-1.5 text-xs font-medium rounded-md transition-colors whitespace-nowrap shrink-0 cursor-pointer ${
                        codeMode === 'source'
                          ? 'bg-white text-slate-900 shadow-sm'
                          : 'text-slate-600 hover:text-slate-900'
                      }`}
                    >
                      Updated Source
                    </button>
                  </div>

                  <button
                    type="button"
                    onClick={() => handleCopy(currentFile.name, currentFile.content)}
                    className="inline-flex items-center gap-1.5 px-3 py-2 text-xs font-medium text-slate-700 bg-white border border-slate-200 hover:bg-slate-50 rounded-lg transition-colors whitespace-nowrap shrink-0 cursor-pointer"
                  >
                    {copiedId === currentFile.name ? (
                      <>
                        <Check className="w-3.5 h-3.5 text-emerald-700" />
                        <span>Copied</span>
                      </>
                    ) : (
                      <>
                        <Copy className="w-3.5 h-3.5" />
                        <span>Copy</span>
                      </>
                    )}
                  </button>

                  <button
                    type="button"
                    onClick={() => handleDownloadSingle(currentFile)}
                    className="inline-flex items-center gap-1.5 px-3 py-2 text-xs font-medium text-slate-700 bg-white border border-slate-200 hover:bg-slate-50 rounded-lg transition-colors whitespace-nowrap shrink-0 cursor-pointer"
                  >
                    <Download className="w-3.5 h-3.5" />
                    <span>Save</span>
                  </button>
                </div>
              </div>

              <div className="overflow-x-auto max-h-[680px] overflow-y-auto bg-slate-950 text-slate-100 text-xs font-mono leading-5">
                {codeMode === 'diff' && bundleLoading && (
                  <div className="p-6 text-slate-400">Loading original bundle for diff comparison...</div>
                )}
                {codeMode === 'diff' && !bundleLoading && bundleError && (
                  <div className="p-6 text-amber-300">
                    Could not load original bundle ({bundleError}). Switch to Updated Source to inspect the file.
                  </div>
                )}
                {codeMode === 'diff' && !bundleLoading && !bundleError && diffResult && (
                  <table className="w-full border-collapse">
                    <tbody>
                      {diffResult.lines.map((line, idx) => {
                        const rowBg =
                          line.type === 'add'
                            ? 'bg-emerald-950/60 text-emerald-100'
                            : line.type === 'del'
                            ? 'bg-rose-950/60 text-rose-200'
                            : 'text-slate-300';
                        const prefix = line.type === 'add' ? '+' : line.type === 'del' ? '-' : ' ';
                        return (
                          <tr key={idx} className={rowBg}>
                            <td className="select-none w-11 px-2 text-right text-slate-500 tabular-nums border-r border-slate-800/80">
                              {line.oldLine ?? ''}
                            </td>
                            <td className="select-none w-11 px-2 text-right text-slate-500 tabular-nums border-r border-slate-800/80">
                              {line.newLine ?? ''}
                            </td>
                            <td className="select-none w-6 text-center font-semibold">
                              {prefix}
                            </td>
                            <td className="pr-4 whitespace-pre">{line.text}</td>
                          </tr>
                        );
                      })}
                    </tbody>
                  </table>
                )}
                {(codeMode === 'source' || (!bundleLoading && !diffResult && !bundleError)) && (
                  <table className="w-full border-collapse">
                    <tbody>
                      {currentFile.content.split('\n').map((line, idx) => (
                        <tr key={idx} className="hover:bg-slate-900/70">
                          <td className="select-none w-12 px-3 text-right text-slate-500 tabular-nums border-r border-slate-800">
                            {idx + 1}
                          </td>
                          <td className="pl-4 pr-4 whitespace-pre text-slate-200">{line}</td>
                        </tr>
                      ))}
                    </tbody>
                  </table>
                )}
              </div>
            </section>
          </div>
        )}

        {activeView === 'configurator' && (
          <div className="grid grid-cols-1 lg:grid-cols-[360px_1fr] gap-6 items-start">
            {/* Parameter Controls */}
            <section className="bg-white border border-slate-200 rounded-xl p-6 space-y-5">
              <div>
                <h2 className="text-base font-semibold text-slate-900">
                  Firmware CDC &amp; UAC1 Mapping
                </h2>
                <p className="text-xs text-slate-600 mt-1">
                  Match the driver runtime arguments to your full-duplex RP2040 firmware.
                </p>
              </div>

              <div className="space-y-4">
                <div>
                  <label className="block text-xs font-semibold text-slate-700 mb-1.5">
                    UAC1 Sample Format
                  </label>
                  <div className="grid grid-cols-2 gap-2">
                    {(['16', '24'] as const).map((bits) => (
                      <button
                        key={bits}
                        type="button"
                        onClick={() => setAudioBits(bits)}
                        className={`py-2 px-3 text-xs font-medium rounded-lg border transition-colors cursor-pointer ${
                          audioBits === bits
                            ? 'bg-blue-700 text-white border-blue-700'
                            : 'bg-white text-slate-700 border-slate-200 hover:bg-slate-50'
                        }`}
                      >
                        {bits}-bit ({bits === '16' ? 'S16_LE' : 'S24_3LE'})
                      </button>
                    ))}
                  </div>
                </div>

                <div>
                  <label className="block text-xs font-semibold text-slate-700 mb-1.5">
                    Sample Rate
                  </label>
                  <div className="grid grid-cols-2 gap-2">
                    {(['48000', '96000'] as const).map((rate) => (
                      <button
                        key={rate}
                        type="button"
                        onClick={() => setSampleRate(rate)}
                        className={`py-2 px-3 text-xs font-medium rounded-lg border font-mono tabular-nums transition-colors cursor-pointer ${
                          sampleRate === rate
                            ? 'bg-blue-700 text-white border-blue-700'
                            : 'bg-white text-slate-700 border-slate-200 hover:bg-slate-50'
                        }`}
                      >
                        {rate} Hz
                      </button>
                    ))}
                  </div>
                </div>

                <div className="grid grid-cols-2 gap-3">
                  <div>
                    <label htmlFor="rx-freq" className="block text-xs font-semibold text-slate-700 mb-1.5">
                      RX Frequency (MHz)
                    </label>
                    <input
                      id="rx-freq"
                      type="number"
                      step="0.001"
                      min="0"
                      max="30"
                      value={rxFreqMhz}
                      onChange={(e) => setRxFreqMhz(e.target.value)}
                      className="w-full px-3 py-2 text-xs font-mono tabular-nums border border-slate-200 rounded-lg focus:outline-2 focus:outline-blue-700"
                    />
                  </div>
                  <div>
                    <label htmlFor="tx-freq" className="block text-xs font-semibold text-slate-700 mb-1.5">
                      TX Frequency (MHz)
                    </label>
                    <input
                      id="tx-freq"
                      type="number"
                      step="0.001"
                      min="0"
                      max="30"
                      value={txFreqMhz}
                      onChange={(e) => setTxFreqMhz(e.target.value)}
                      className="w-full px-3 py-2 text-xs font-mono tabular-nums border border-slate-200 rounded-lg focus:outline-2 focus:outline-blue-700"
                    />
                  </div>
                </div>

                <div>
                  <label htmlFor="tx-freq-cmd" className="block text-xs font-semibold text-slate-700 mb-1.5">
                    TX Tune CDC Command
                  </label>
                  <select
                    id="tx-freq-cmd"
                    value={txFreqCmd}
                    onChange={(e) => setTxFreqCmd(e.target.value as 'TXFREQ' | 'FREQ')}
                    className="w-full px-3 py-2 text-xs font-mono border border-slate-200 rounded-lg bg-white focus:outline-2 focus:outline-blue-700"
                  >
                    <option value="TXFREQ">TXFREQ,&lt;hz&gt; (auto-falls back to FREQ)</option>
                    <option value="FREQ">FREQ,&lt;hz&gt; (shared DDC/DUC NCO)</option>
                  </select>
                </div>

                <div>
                  <label htmlFor="ptt-cmd" className="block text-xs font-semibold text-slate-700 mb-1.5">
                    PTT / T/R CDC Command
                  </label>
                  <select
                    id="ptt-cmd"
                    value={pttCmd}
                    onChange={(e) => setPttCmd(e.target.value as typeof pttCmd)}
                    className="w-full px-3 py-2 text-xs font-mono border border-slate-200 rounded-lg bg-white focus:outline-2 focus:outline-blue-700"
                  >
                    <option value="TX">TX,1 / TX,0 (default, auto-disables if ERR)</option>
                    <option value="PTT">PTT,1 / PTT,0</option>
                    <option value="TR">TR,1 / TR,0 (1 = TX, 0 = RX)</option>
                    <option value="TR_INV">TR,0 / TR,1 (~T/R active-low hardware polarity)</option>
                    <option value="NONE">NONE (continuous duplex / auto-key)</option>
                  </select>
                </div>

                <div>
                  <div className="flex items-center justify-between mb-1.5">
                    <label htmlFor="tx-gain" className="text-xs font-semibold text-slate-700">
                      TX Digital Drive Gain
                    </label>
                    <span className="text-xs font-mono tabular-nums text-slate-600">
                      {txGainDb} dB ({txScale.toFixed(3)}x)
                    </span>
                  </div>
                  <input
                    id="tx-gain"
                    type="range"
                    min={-60}
                    max={0}
                    step={1}
                    value={txGainDb}
                    onChange={(e) => setTxGainDb(Number(e.target.value))}
                    className="w-full accent-blue-700 cursor-pointer"
                  />
                </div>
              </div>
            </section>

            {/* Generated Args & CDC Transcript */}
            <div className="space-y-6">
              <section className="bg-white border border-slate-200 rounded-xl p-6 space-y-3">
                <div className="flex items-center justify-between gap-4">
                  <h2 className="text-base font-semibold text-slate-900">
                    SoapySDR Device Arguments
                  </h2>
                  <button
                    type="button"
                    onClick={() => handleCopy('dev-args', `SoapySDRUtil --probe="${deviceArgsString}"`)}
                    className="inline-flex items-center gap-1.5 px-3 py-1.5 text-xs font-medium text-slate-700 bg-slate-100 hover:bg-slate-200 rounded-lg transition-colors cursor-pointer"
                  >
                    {copiedId === 'dev-args' ? (
                      <>
                        <Check className="w-3.5 h-3.5 text-emerald-700" />
                        <span>Copied</span>
                      </>
                    ) : (
                      <>
                        <Copy className="w-3.5 h-3.5" />
                        <span>Copy Probe</span>
                      </>
                    )}
                  </button>
                </div>
                <pre className="bg-slate-950 text-slate-100 rounded-lg p-4 text-xs font-mono overflow-x-auto">
                  {`SoapySDRUtil --probe="${deviceArgsString}"`}
                </pre>
              </section>

              <section className="bg-white border border-slate-200 rounded-xl overflow-hidden">
                <div className="px-6 py-4 border-b border-slate-200 flex items-center justify-between">
                  <h2 className="text-base font-semibold text-slate-900">
                    Simulated CDC Command Sequence
                  </h2>
                  <span className="text-xs text-slate-500 font-mono">115200 8N1 · \r\n</span>
                </div>
                <div className="overflow-x-auto">
                  <table className="w-full text-xs text-left border-collapse">
                    <thead>
                      <tr className="bg-slate-50 border-b border-slate-200 text-slate-600 font-semibold">
                        <th className="py-2.5 px-4">Phase</th>
                        <th className="py-2.5 px-4">Driver TX (CDC)</th>
                        <th className="py-2.5 px-4">Expected Reply</th>
                        <th className="py-2.5 px-4">Driver Behavior</th>
                      </tr>
                    </thead>
                    <tbody className="divide-y divide-slate-200">
                      {cdcTranscript.map((row, idx) => (
                        <tr key={idx} className="hover:bg-slate-50/70">
                          <td className="py-3 px-4 font-medium text-slate-900 whitespace-nowrap">{row.phase}</td>
                          <td className="py-3 px-4 font-mono text-blue-800 whitespace-nowrap">{row.host}</td>
                          <td className="py-3 px-4 font-mono text-slate-700 whitespace-nowrap">{row.device}</td>
                          <td className="py-3 px-4 text-slate-600">{row.note}</td>
                        </tr>
                      ))}
                    </tbody>
                  </table>
                </div>
              </section>
            </div>
          </div>
        )}

        {activeView === 'build' && (
          <div className="grid grid-cols-1 lg:grid-cols-2 gap-6">
            <section className="bg-white border border-slate-200 rounded-xl p-6 space-y-4">
              <div className="flex items-center justify-between">
                <h2 className="text-base font-semibold text-slate-900">1. Build &amp; Install Driver</h2>
                <Terminal className="w-4 h-4 text-slate-400" />
              </div>
              <p className="text-sm text-slate-600">
                Download the updated driver archive, extract it next to your <code className="text-xs bg-slate-100 px-1.5 py-0.5 rounded">miniaudio.h</code> header
                (keep your vendored <code className="text-xs bg-slate-100 px-1.5 py-0.5 rounded">miniaudio.h</code> in <code className="text-xs bg-slate-100 px-1.5 py-0.5 rounded">Soapy-Dev-iCE/</code>), and build with CMake:
              </p>
              <pre className="bg-slate-950 text-slate-100 rounded-lg p-4 text-xs font-mono overflow-x-auto leading-6">
{`tar -xf Soapy-Dev-iCE-duplex.tar
cd Soapy-Dev-iCE
mkdir -p build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr/local
make -j$(nproc)
sudo make install
sudo ldconfig`}
              </pre>
            </section>

            <section className="bg-white border border-slate-200 rounded-xl p-6 space-y-4">
              <div className="flex items-center justify-between">
                <h2 className="text-base font-semibold text-slate-900">2. Verify RX, TX &amp; Full-Duplex</h2>
                <Terminal className="w-4 h-4 text-slate-400" />
              </div>
              <p className="text-sm text-slate-600">
                Confirm SoapySDR reports 1 RX channel, 1 TX channel, full-duplex capability, and CS16 native format, then run the Python duplex test:
              </p>
              <pre className="bg-slate-950 text-slate-100 rounded-lg p-4 text-xs font-mono overflow-x-auto leading-6">
{`SoapySDRUtil --find="driver=2026sdr"
SoapySDRUtil --probe="driver=2026sdr"

# RX only
python3 test_driver.py --mode rx --freq 7100000 --rate 48000

# TX complex baseband tone (+1500 Hz)
python3 test_driver.py --mode tx --tx-freq 7100000 --tone-hz 1500 --tx-gain -6

# Simultaneous RX + TX full-duplex
python3 test_driver.py --mode duplex --freq 7100000 --tx-freq 7100000 --tone-hz 1500`}
              </pre>
            </section>

            <section className="bg-white border border-slate-200 rounded-xl p-6 space-y-3 lg:col-span-2">
              <h2 className="text-base font-semibold text-slate-900">
                Important Note on Vendored miniaudio.h
              </h2>
              <p className="text-sm text-slate-600 leading-relaxed">
                Your original <code className="text-xs bg-slate-100 px-1.5 py-0.5 rounded">miniaudio.h</code> was not included inside <code className="text-xs bg-slate-100 px-1.5 py-0.5 rounded">ai_bundle_ab363998.txt</code>,
                so keep the existing <code className="text-xs bg-slate-100 px-1.5 py-0.5 rounded">miniaudio.h</code> file in your local <code className="text-xs bg-slate-100 px-1.5 py-0.5 rounded">Software/Soapy-Dev-iCE/</code> directory when extracting or copying these updated files.
              </p>
            </section>
          </div>
        )}
      </main>
    </div>
  );
}

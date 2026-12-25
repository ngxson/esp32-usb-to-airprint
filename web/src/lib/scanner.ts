// Why the scanner page cannot scan: no printer attached, or one whose scanner
// the firmware does not drive (printer_driver_t.scanner).
export function noScannerMessage(printerConnected: boolean | undefined, model?: string): string {
  return printerConnected
    ? `No scanner support for ${model || 'this printer'}. You can still print.`
    : 'No scanner connection. Make sure that the printer is on and the USB cable is connected.';
}

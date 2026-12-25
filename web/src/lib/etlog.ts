export type EventRow = [string,number,number,number,number,number,number,number];
export interface Board {version:number; dpi:number; ssid:string; result:number; unlock:number; uptime:number; token:string; log:EventRow[]}
const ipp: Record<number,string> = {
  0x400:'Incomplete IPP request. Open the print dialog. Send the job again.',
  0x404:'This job cannot accept another document. Start a new job.',
  0x406:'The job is not in the queue. Send the job again.',
  0x40a:'The server cannot read this document. Use AirPrint or select a PDF in the dashboard.',
  0x40b:'Invalid print option. Use one side of Letter or A4 paper.',
  0x40f:'Invalid compression. Send uncompressed URF or PWG raster data.',
  0x411:'Raster data error. See the log for this job.',
  0x500:'Internal IPP error. Send one page at 300 dpi.',
  0x501:'Invalid IPP operation. Select the AirPrint printer again.',
  0x503:'Incorrect IPP version. Use the system print dialog.',
  0x504:'Print transfer error. Before you try again, read the USB and page messages.',
  0x506:'Printer unavailable. Make sure that the printer is on and the USB cable is connected.',
  0x507:'Printer busy or unavailable. Wait until the printer is ready.',
  0x508:'The client canceled the job.'
};
const notes: Record<string,string> = {
  expired:'The server did not receive the document in time. Send the job again.',
  claim:'USB printer unavailable. Make sure that the USB cable is connected and the printer is ready.',
  memory:'Not enough memory. Select 300 dpi. Send one page.',
  stream:'The server did not receive all the data. Keep the device connected to Wi-Fi.',
  encoding:'Incorrect color format. Use 8-bit gray or 24-bit RGB.',
  format:'Invalid raster data. Print a one-page PDF from the dashboard.',
  options:'Invalid print settings. Use one paper size and one resolution per job. Print on one side only.',
  empty:'Incomplete page data. Make sure that the document contains the selected pages.',
  output:'The transfer stopped. Before you send the job again, examine the paper and the printer lights.',
  page:'Page setup error. Select Letter or A4. See the log for USB errors.',
  usb:'USB transfer error. Make sure that the printer is on and the cable is connected.',
  flush:'No confirmation of the last USB transfer. Before you try again, examine the printed pages.',
  disconnect:'No USB connection. Make sure that the printer is on. Connect the USB cable again.',
  model:'Incorrect USB device. Connect the Epson ET-2400.',
  wifi:'No Wi-Fi connection. Make sure that the network name and password are correct.',
  sent:'USB transfer completed. Make sure that you have all the pages.',
  cancel:'Request canceled.'
};
export function explain(e:EventRow) {
  if(e[0]==='scanned')return 'USB scan completed.';
  if(e[0]==='scanerr')return ['Scan error.', 'No ESC/I-2 connection. Make sure that the printer is on.', 'Epson INFO error. Close other scanner applications.', 'Scanner capability error. See the serial log.', 'Scan setup error. Select A4 at 150 dpi.', 'The scanner did not start. Wait until the scanner is ready.', 'Image transfer error. Use a lower resolution.', 'The scanner did not close the session. Turn the printer off. Then turn it on.'][e[2]]||'See the Scanner tab.';
  return e[0]==='ipp' ? ipp[e[2]] || 'Invalid IPP request. Make sure that the print settings are correct.' : notes[e[0]] || e[0];
}
export function detail([type,id,code,dpi,pages,bytes,ms]:EventRow) {
  return [id&&'Job #'+id,({scanerr:'Scan error',scanned:'Scan',ipp:'IPP',wifi:'Wi-Fi',usb:'USB',flush:'USB confirmation',disconnect:'USB connection',claim:'Printer connection',model:'Printer model',memory:'Memory',output:'Printer output',page:'Page setup',encoding:'Color format',empty:'Page data',options:'Print settings',format:'Raster format',stream:'Data transfer',sent:'Print job',cancel:'Cancellation',expired:'Timeout'} as Record<string,string>)[type]||type,code&&(type==='scanerr'?'stage '+code:type==='wifi'?'reason '+code:'0x'+code.toString(16).padStart(4,'0')),dpi&&dpi+' dpi',pages&&(type==='page'?'page '+pages:pages+(pages===1?' page':' pages')),bytes&&bytes.toLocaleString()+' B',ms&&(ms/1000).toFixed(1)+' s'].filter(Boolean).join(' · ');
}
export function network(hex:string){
  return new TextDecoder().decode(Uint8Array.from(hex.match(/../g)||[],x=>parseInt(x,16)));
}
export const result = ['', 'The server connected to the new network and saved the settings.', 'Connection timeout. The server kept the previous settings.',
 'Authentication error. Make sure that the password and security mode are correct. The server kept the previous settings.',
 'The server did not save the new settings. The server kept the previous settings.',
 'Network unavailable. Make sure that the network name is correct and the network operates at 2.4 GHz. The server kept the previous settings.'];

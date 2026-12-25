import sys,os,subprocess as sp, time,http.client,json,struct
sys.path.insert(0,'tools')
from test_et2400 import request,attr,u32
def send(path,body=None):
 c=http.client.HTTPConnection('127.0.0.1',18639,timeout=3)
 c.request('GET' if body==None else 'POST',path,body)
 res=c.getresponse()
 b=res.read();c.close()
 return res.status,b
def get():return json.loads(send('/et/status')[1])
for u in [False,True]:
 env=dict(os.environ,PRINTER_DRIVER='epson-et2400',ASAN_OPTIONS='detect_leaks=0',UBSAN_OPTIONS='halt_on_error=1')
 if u:env['UNLOCK']='1'
 p=sp.Popen(['host/airprint_host','18639'],env=env)
 try:
  time.sleep(.45)
  token=get()['token'].encode()
  assert send('/et/dpi',b'q'*32+b'300')[0]==403
  assert send('/et/dpi',token+b'450')[0]==400
  if not u:
   assert send('/et/wifi',token+b'\4Home12345678')[0]==403
   print('PASS locked Wi-Fi and invalid settings',flush=True)
   continue
  for dpi in [600,300]:
   assert send('/et/dpi',token+str(dpi).encode())[0]==200
   res=request(18639,11)
   assert b'RS'+str(dpi).encode() in res and b'RS300-600' not in res
   for tag in ['printer-resolution-default','printer-resolution-supported','pwg-raster-document-resolution-supported']:
    assert attr(0x32,tag,struct.pack('>IIB',dpi,dpi,3)) in res,tag
  print('PASS IPP, PWG and URF resolution switching',flush=True)
  assert send('/ipp/print',b'broken')[0]==400
  assert get()['log'][0][0]=='ipp'
  import xml.etree.ElementTree as ET
  ET.fromstring(send('/eSCL/ScannerCapabilities')[1])
  con=http.client.HTTPConnection('127.0.0.1',18639,timeout=4)
  con.request('POST','/eSCL/ScanJobs',b'<ScanSettings><Width>1200</Width><Height>850</Height><XResolution>150</XResolution><YResolution>150</YResolution><InputSource>Platen</InputSource></ScanSettings>')
  res=con.getresponse()
  job=res.getheader('Location')
  assert res.status==201 and job,(res.status,job)
  res.read();con.close()
  assert send(job+'/NextDocument')==(200,open('out/card.jpg','rb').read())
  print('PASS eSCL simulated scan',flush=True)
  sp.run(['node','ui.mjs'],check=True,timeout=32)
  assert send('/et/dpi',token+b'300')[0]==409
 finally:
  p.terminate();p.wait()

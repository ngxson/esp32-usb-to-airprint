import {chromium} from '../../web/node_modules/playwright-core/index.mjs';
import assert from 'node:assert/strict';
const browser=await chromium.launch({executablePath:process.env.CHROME_PATH || '/usr/bin/chromium',args:['--no-sandbox','--disable-dev-shm-usage']})
try{
const page=await browser.newPage({viewport:{width:390,height:844}});
page.setDefaultTimeout(8000)
page.on('pageerror',e=>console.log('pageerror',e.message))
await page.goto('http://127.0.0.1:18639/#/printer')
await page.getByText('AirPrint resolution').waitFor();
const btn=name=>page.getByRole('button',{name,exact:true})
await page.getByText(/Incomplete IPP request/).waitFor();
const [file]=await Promise.all([page.waitForEvent('download'),btn('Export log').click()]);
assert.match((await import('node:fs')).readFileSync(await file.path(),'utf8'),/Incomplete IPP request/);console.log('PASS log export');
const help=async n=>{
  await page.locator('#card-help').waitFor()
  assert.match(await page.locator('#card-help').innerText(),/The front appears above the back/)
  assert.equal(await btn('ID card copy').count(),n)
  assert.equal(await page.locator('button[aria-describedby="card-help"]').count(),n)
  assert(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth))
}
await page.goto('http://127.0.0.1:18639/#/process')
await help(2)
await page.goto('http://127.0.0.1:18639/#/scanner')
await btn('ID card').click()
await btn('150 dpi').click()
await btn('Scan').click()
await btn('Download').first().waitFor()
const status=await (await page.request.get('http://127.0.0.1:18639/scan/status')).json()
assert.equal(status.state,'done')
assert.equal(status.lines,425)
assert.deepEqual(await (await page.request.get('http://127.0.0.1:18639/scan/last.jpg')).body(),(await import('node:fs')).readFileSync('out/card.jpg'))
console.log('PASS USB mock to Scanner dashboard, 600 x 425 JPEG')
await btn('Edit pages').click()
await page.getByText('Scan available in Page editor.').waitFor()
await page.goto('http://127.0.0.1:18639/#/process')
await page.getByRole('heading',{name:'Page editor'}).waitFor()
await help(1)
await btn('Turn right').click()
await btn('Save as PDF').click()
await page.getByText(/PDF available in Files/).waitFor()
let question=''
page.once('dialog',async d=>{question=d.message();await d.dismiss()})
await btn('Remove all pages').click()
assert.match(question,/Remove all pages from Page editor/)
assert.equal(await page.locator('.item').count(),1)
const fits=async()=>assert(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth),page.url())
await fits()
await page.goto('http://127.0.0.1:18639/#/files')
await page.getByText(/This browser stores/).waitFor()
await fits()
await page.setViewportSize({width:1280,height:850})
await page.getByRole('link',{name:/Page editor/}).first().click()
await btn('Save as PDF').waitFor()
await help(1)
await btn('ID card copy').click()
await page.getByText(/The PDF shows both sides on one page/).waitFor()
await btn('Scan front').waitFor()
await btn('Scan back').waitFor()
await btn('Done').click()
console.log('PASS ID card help in empty and populated editor and dialog')
await fits()
await page.setViewportSize({width:390,height:844})
console.log('PASS Page editor, PDF export, confirmation, Files, desktop and mobile')
await page.goto('http://127.0.0.1:18639/#/printer')
await btn('600 dpi').click();
await page.getByText(/The server saved the resolution/).waitFor()
assert.equal((await (await page.request.get('http://127.0.0.1:18639/et/status')).json()).dpi,600)
await btn('Change Wi-Fi').click()
await page.getByLabel('2.4 GHz network name').fill('TrialHome')
await page.locator('input[type=password]').fill('short');
await btn('Test and save Wi-Fi').click()
await page.getByText(/password of 8 to 63 bytes/).waitFor();
await page.locator('input[type=password]').fill('demo-secret-only')
assert(await page.evaluate(()=>document.documentElement.scrollWidth<=window.innerWidth))
await btn('Test and save Wi-Fi').click()
await page.getByText(/Wi-Fi test in progress/).waitFor()
assert(!(await page.content()).includes('demo-secret-only'))
console.log('PASS mobile dashboard, DPI, Wi-Fi validation and submit')
}finally{await browser.close()}

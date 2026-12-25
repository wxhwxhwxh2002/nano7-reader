// Run with Node and Playwright available on the module path. Uses a fresh Chrome profile.
const { chromium } = require('playwright');
const path = require('node:path');
const assert = require('node:assert/strict');

async function run() {
  const browser = await chromium.launch({ channel: 'chrome', headless: true });
  try {
    const page = await browser.newPage();
    await page.route('http://localhost/studio', route => route.fulfill({
      contentType: 'text/html', path: path.join(__dirname, '../studio/reader-studio.html'),
    }));
    await page.goto('http://localhost/studio');
    const result = await page.evaluate(async () => {
      const root = await navigator.storage.getDirectory();
      async function imageFile(name, width, height, color = 'white') {
        const canvas = document.createElement('canvas');
        canvas.width = width;
        canvas.height = height;
        const ctx = canvas.getContext('2d');
        ctx.fillStyle = color;
        ctx.fillRect(0, 0, width, height);
        const png = await new Promise(resolve => canvas.toBlob(resolve));
        const file = new File([png], name);
        Object.defineProperty(file, 'webkitRelativePath', {value: 'Comic/' + name});
        return file;
      }
      const opts = {genFit: true, genZoom: true, genZoom4: true, srcMode: 'reencode',
        codec: 'auto', doSplit: true};
      const plan = (files, options = opts) =>
        buildExportPlan(root, [{kind: 'folder', name: 'Comic', files}], options);
      const spread = await imageFile('01.png', 31, 10);
      const collision = await plan([spread, await imageFile('01_1.jpg', 10, 22)]);
      const initial = await plan([spread]);
      await commitPlan(initial);
      const repeat = await plan([spread]);
      const fitOnly = {...opts, genZoom: false, genZoom4: false};
      const compact = await plan([spread], fitOnly);
      const books = await findBooks(root);
      const comic = await books.getDirectoryHandle('Comic');
      const changed = await comic.getFileHandle('01_2.jpg');
      const writer = await changed.createWritable();
      await writer.write('another process changed this destination');
      await writer.close();
      let interrupted = false;
      try { await commitPlan(compact); }
      catch (err) { interrupted = err.message.includes('The target changed'); }
      const countStale = async () => {
        let count = 0;
        for (const st of compact.staleSidecars) if (await existingFile(books, st.path)) count++;
        return count;
      };
      const retained = await countStale();
      await commitPlan(await plan([spread], fitOnly));
      const color = await plan([await imageFile('color.png', 10, 22, 'red')]);
      return {collision: collision.errors.length > 0, repeated: repeat.overwrites.length,
        created: repeat.creates.length, interrupted, retained, remaining: await countStale(),
        colorZoom4: color.files.some(f => f.relPath.endsWith('.zoom4'))};
    });
    assert.deepEqual(result, {collision: true, repeated: 8, created: 0, interrupted: true,
      retained: 4, remaining: 0, colorZoom4: false});
    console.log('PASS split names, repeat export, interrupted write, delayed cleanup and color fallback');
    const fonts = await page.evaluate(async () => {
      const root = await navigator.storage.getDirectory();
      // Test planning and commit with deterministic bytes, independent of installed fonts.
      buildRnfFromFont = async () => new Uint8Array([82, 78, 70, 49]);
      const item = name => ({kind:'font', name, file:new File(['sample'], 'test.ttf')});
      const plan = (...names) => buildExportPlan(root, names.map(item));
      await commitPlan(await plan('Shape'));
      const overwrite = await plan('Shape');
      const repeated = await plan('New', 'New');
      const mixedCase = await plan('shape');
      const directory = await root.getDirectoryHandle('Fonts');
      for (let i = 0; i < 15; ++i) await directory.getFileHandle(i + '.rnf', {create:true});
      const excess = await plan('Extra');
      const another = await root.getDirectoryHandle('other', {create:true});
      const bad = await buildExportPlan(another, [item('Truncated')]);
      const original = FileSystemFileHandle.prototype.getFile;
      let caught = false;
      try {
        FileSystemFileHandle.prototype.getFile = async () => new File(['bad'], 'Truncated.rnf');
        await commitPlan(bad);
      } catch (err) {
        caught = err.message.includes('Verification after writing failed');
      } finally {
        FileSystemFileHandle.prototype.getFile = original;
      }
      return [overwrite.overwrites, repeated.errors.length > 0, mixedCase.errors.length > 0,
        excess.errors.some(e => e.includes('16')), caught];
    });
    assert.deepEqual(fonts, [['Fonts/Shape.rnf'], true, true, true, true]);
    console.log('PASS font replacement, duplicates, case, 16-font cap and failed readback');
  } finally {
    await browser.close();
  }
}
run().catch(err => { console.error(err); process.exitCode = 1; });

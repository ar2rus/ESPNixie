// Optional: run with Playwright and a Chromium executable.
const { chromium } = require('playwright');
const { pathToFileURL } = require('node:url');
const path = require('node:path');
const assert = require('node:assert/strict');
(async () => {
  const browser = await chromium.launch({ executablePath: process.env.CHROME });
  try {
    for (const width of [1240, 390]) {
      const page = await browser.newPage({ viewport: { width, height: 960 } });
      page.setDefaultTimeout(5000);
      const errors = [];
      page.on('pageerror', (e) => errors.push(String(e)));
      await page.goto(pathToFileURL(path.resolve('build/ESPNixie-demo.html')).href);
      await page.waitForSelector('#light', { timeout: 5000 });
      for (const i of [0, 1, 2, 3, 4, 5]) {
        await page.locator('[data-tab="' + i + '"]').click();
        if (i === 2) {
          await page.waitForSelector('#radar button', { timeout: 3000 });
          const box = await page.locator('#radar').boundingBox();
          assert.ok(box.width > 260 && box.height > 260);
        }
        assert.ok(
          await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth),
          'overflow ' + width + ' ' + i,
        );
        if (i === 0 || i === 2)
          await page.screenshot({ path: 'build/ui-' + width + '-' + i + '.png', fullPage: true });
      }
      await page.locator('[data-tab="0"]').click();
      await page.locator('#light').click();
      await page.locator('#brightness').fill('255');
      await page.waitForTimeout(300);
      assert.deepEqual(
        await page.evaluate(() => [demo.settings.modes[0].light, demo.settings.modes[0].brightness]),
        [false, 255],
      );
      await page.locator('#active').selectOption('1');
      await page.waitForTimeout(300);
      assert.equal(await page.evaluate(() => demo.settings.active), 1);
      await page.locator('[data-tab="2"]').click();
      await page.locator('#radar [data-place="2"]').click();
      await page.locator('[data-pin="0"]').click();
      await page.locator('button.primary').click();
      await page.waitForFunction(() => demo.settings.pin[0] === 103, null, { timeout: 3000 });
      await page.locator('[data-tab="4"]').click();
      await page.locator('#zone').selectOption('15');
      await page.locator('button.primary').click();
      await page.waitForFunction(() => demo.settings.zone === 15, null, { timeout: 3000 });
      await page.locator('[data-tab="3"]').click();
      await page.locator('#controlEnabled').click();
      await page.locator('#base').fill('home/nixie-test');
      await page.locator('button.primary').click();
      await page.waitForFunction(
        () => !demo.settings.controlEnabled && demo.settings.base === 'home/nixie-test',
        null,
        { timeout: 3000 },
      );
      await page.locator('[data-tab="1"]').click();
      await page.locator('#d5').fill('12');
      await page.locator('button.primary').click();
      await page.waitForFunction(() => demo.settings.modes[1].seconds[5] === 12, null, { timeout: 3000 });
      assert.deepEqual(errors, []);
      console.log(width, 'px OK');
    }
  } finally {
    await browser.close();
  }
})().catch((err) => {
  console.error(err);
  process.exit(1);
});

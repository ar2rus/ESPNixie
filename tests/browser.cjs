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
      let maps = 0;
      await page.route('https://www.openstreetmap.org/**', (route) => {
        maps++;
        return route.fulfill({ contentType: 'text/html', body: '<p>OpenStreetMap</p>' });
      });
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
        if (i <= 2) await page.screenshot({ path: 'build/ui-' + width + '-' + i + '.png', fullPage: true });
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
      assert.equal(maps, 0);
      const popup = page.waitForEvent('popup');
      await page.locator('#raw').click();
      const raw = await popup;
      await raw.waitForLoadState();
      assert.match(await raw.locator('body').innerText(), /HTTP 200[\s\S]*"devices"[\s\S]*Метеопост/);
      await raw.close();
      await page.locator('#toggleMap').click();
      await page.waitForFunction(() => document.querySelector('#osm').src.includes('marker=53.215,50.14'));
      await page.locator('#places [data-place="2"]').click();
      await page.waitForFunction(() => document.querySelector('#osm').src.includes('marker=53.158,50.178'));
      await page.locator('#toggleMap').click();
      await page.locator('#rule').selectOption('2');
      await page.locator('button.primary').click();
      await page.waitForFunction(() => demo.settings.temperatureMode === 2);
      await page.waitForFunction(() => !working);
      assert.equal(await page.evaluate(() => demo.status.values[0].v), -7.9);
      await page.locator('#rule').selectOption('3');
      await page.locator('button.primary').click();
      await page.waitForFunction(() => demo.settings.temperatureMode === 3);
      await page.waitForFunction(() => !working);
      assert.equal(await page.evaluate(() => demo.status.values[0].v), -8.1);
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
      await page.selectOption('#newSource', '5');
      await page.click('#addStep');
      await page.fill('#sec1', '12');
      await page.click('#on1');
      await page.click('[data-row="1"] [data-move="-1"]');
      await page.selectOption('#newSource', '2');
      await page.click('#addStep');
      await page.click('[data-row="1"] [data-move="0"]');
      await page.selectOption('#newSource', '-1');
      await page.fill('#nameNew', 'Ветер');
      await page.fill('#topicNew', 'outside/wind');
      await page.fill('#fieldNew', 'gust.speed');
      await page.click('#addStep');
      await page.click('button.primary');
      await page.waitForFunction(() => !working && demo.settings.modes[1].steps.length === 3);
      const expected = [
        { source: 5, enabled: false, seconds: 12 },
        { source: 2, enabled: true, seconds: 3 },
        { source: 7, enabled: true, seconds: 3 },
      ];
      assert.deepEqual(await page.evaluate(() => demo.settings.modes[1].steps), expected);
      assert.equal(await page.evaluate(() => demo.settings.feeds[2].topic), 'outside/wind');
      assert.equal(await page.evaluate(() => demo.settings.feeds[2].field), 'gust.speed');
      assert.equal(await page.isChecked('#on0'), false);
      assert.equal(await page.inputValue('#sec0'), '12');
      await page.selectOption('#edit', '2');
      assert.equal(await page.isDisabled('#addStep'), true);
      assert.equal(await page.locator('.step').count(), 16);
      await page.selectOption('#edit', '1');
      await page.click('#on0');
      await page.selectOption('#src1', '1');
      await page.click('button.primary');
      await page.waitForFunction(() => !working && demo.settings.modes[1].steps[0].enabled);
      assert.equal(await page.evaluate(() => demo.settings.modes[1].steps[1].source), 1);
      assert.equal(await page.inputValue('#sec0'), '12');
      for (let i = 0; i < 3; i++) await page.click('[data-row="0"] [data-move="0"]');
      await page.click('button.primary');
      await page.waitForFunction(() => demo.settings.modes[1].steps.length === 0);
      assert.equal(await page.evaluate(() => demo.settings.feeds[2].topic), 'outside/wind');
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

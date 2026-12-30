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
      await page.route('https://tile.openstreetmap.org/**', (route) => {
        maps++;
        return route.fulfill({ contentType: 'text/html', body: '<p>OpenStreetMap</p>' });
      });
      await page.goto(pathToFileURL(path.resolve('build/ESPNixie-demo.html')).href);
      await page.waitForSelector('#light', { timeout: 5000 });
      const attempts = await page.evaluate(async () => {
        const real = window.fetch;
        let reads = 0,
          writes = 0;
        window.fetch = async (url, options) => {
          if (options?.method === 'POST') {
            writes++;
            throw new TypeError('lost reply');
          }
          if (url === '/api/settings' && ++reads === 1) return new Response('{"ssid":');
          return real(url, options);
        };
        try {
          const restored = await api('settings');
          try {
            await api('control', { cmd: 'light', value: 'toggle' });
          } catch {}
          return [reads, writes, restored.zone];
        } finally {
          window.fetch = real;
        }
      });
      assert.deepEqual(attempts, [2, 1, 4]);
      for (const i of [0, 1, 2, 3, 4, 5]) {
        await page.locator('[data-tab="' + i + '"]').click();
        if (i === 2) {
          await page.waitForSelector('#radar button', { timeout: 3000 });
          const box = await page.locator('#radar').boundingBox();
          assert.ok(box.width > 260 && box.height > 260);
        }
        if (i === 5) {
          await page.getByText('12 с · код 200', { exact: true }).waitFor();
          await page.getByText('3010 мс', { exact: true }).waitFor();
          assert.equal(await page.getByText('Тайм-ауты SPI', { exact: true }).count(), 1);
        }
        assert.ok(
          await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth),
          'overflow ' + width + ' ' + i,
        );
        if (i <= 2 || i === 4)
          await page.screenshot({ path: 'build/ui-' + width + '-' + i + '.png', fullPage: true });
      }
      await page.locator('[data-tab="0"]').click();
      await page.waitForFunction(() => lastFrame > 0);
      assert.equal(await page.locator('#values .card').count(), 2);
      await page.click('#moreValues');
      assert.equal(await page.locator('#values .card').count(), 6);
      assert.equal(await page.inputValue('#pressureHours'), '3');
      assert.match(await page.innerText('#values'), /Рост[\s\S]*\+1,6 мм за 3 ч/);
      assert.doesNotMatch(await page.innerText('#values'), /Собираем|замер/);
      for (const [hours, onset, full] of [[3, 5, 20], [6, 9, 38], [12, 17, 70]]) {
        const colors = await page.evaluate(([h, low, high]) => {
          const sample = (v) => gradientColors(0, v / 10, h);
          return [
            !sample(low - 1) && !sample(1 - low),
            (sample(low)[5] >> 8) & 255,
            sample(-low)[0] >> 16,
            sample(high)[5],
            sample(-high)[0],
          ];
        }, [hours, onset, full]);
        assert.deepEqual(colors, [true, 102, 102, 0x10ff42, 0xff1608]);
      }
      for (const [hours, expected] of [
        [6, /Падение[\s\S]*-1,3 мм за 6 ч/],
        [12, /Стабильно[\s\S]*\+0,2 мм за 12 ч/],
        [0, null],
        [3, /Рост/],
      ]) {
        await page.selectOption('#pressureHours', String(hours));
        await page.waitForFunction((h) => demo.settings.pressureHours === h, hours);
        await page.evaluate(() => refresh());
        assert.equal(await page.isVisible('#gradientTest'), !!hours);
        if (hours > 3) {
          assert.deepEqual(await page.evaluate(() => {
            const until = previewUntil;
            previewUntil = Date.now() + 5500;
            const green = display().gradient[5];
            previewUntil = Date.now() + 2500;
            const red = display().gradient[0];
            previewUntil = until;
            return [green, red];
          }), [0x10ff42, 0xff1608]);
        }
        if (expected) assert.match(await page.innerText('#values'), expected);
        else assert.doesNotMatch(await page.innerText('#values'), /мм за|замер/);
      }
      await page.click('#gradientTest');
      await page.waitForFunction(() => document.getElementById('current').textContent === 'Проверка · Рост');
      assert.equal(await page.evaluate(() => display().gradient[5]), 0x10ff42);
      await page.evaluate(() => {
        previewUntil = Date.now() + 2450;
      });
      await page.waitForFunction(
        () => document.getElementById('current').textContent === 'Проверка · Падение',
      );
      assert.equal(await page.evaluate(() => display().gradient[0]), 0xff1608);
      await page.evaluate(() => {
        previewUntil = 0;
      });
      await page.waitForFunction(() => !document.getElementById('current').textContent.includes('Проверка'));
      assert.equal(await page.evaluate(() => demo.settings.pressureHours), 3);
      assert.deepEqual(
        await page.evaluate(() =>
          [
            pressureHint({ v: 761, points: 1, trend: 0 }),
            pressureHint({ v: 761, points: 4, trend: 4, delta: 0 }),
            pressureHint({ v: 761, points: 19, trend: 5, delta: 0.3 }),
          ].map((s) => s.replace(/<[^>]+>/g, '')),
        ),
        ['', '↗ Вверх после спада0,0 мм за 3 ч', '↘ Вниз после роста+0,3 мм за 3 ч'],
      );
      const roomFrame = await page.evaluate(() => {
        const feed = demo.settings.feeds[0],
          reading = demo.status.values[4],
          mode = live.mode;
        try {
          demo.settings.feeds[0] = { ...feed, field: 'temperature', decimals: 1 };
          demo.status.values[4] = { v: 23.9 };
          live.mode = 'mqtt1';
          const { digits, dots } = display();
          return { digits, dots };
        } finally {
          demo.settings.feeds[0] = feed;
          demo.status.values[4] = reading;
          live.mode = mode;
        }
      });
      assert.deepEqual(roomFrame, { digits: '  239 ', dots: 8 });
      const noReading = await page.evaluate(() => {
        const old = state.values[4],
          online = state.broker,
          enabled = cfg.mqtt;
        try {
          return [
            [true, true],
            [true, true, 4680],
            [true, false],
            [false, false],
          ].map(([mqtt, broker, stale]) => {
            state.values[4] = stale ? { lastAt: state.epoch - stale } : {};
            cfg.mqtt = mqtt;
            state.broker = broker;
            update();
            return document.querySelectorAll('#values .card')[4].querySelector('small:last-child')
              .textContent;
          });
        } finally {
          cfg.mqtt = enabled;
          state.broker = online;
          state.values[4] = old;
          update();
        }
      });
      assert.deepEqual(noReading, [
        'Ждём данные MQTT',
        'Нет обновлений 1 ч 18 мин',
        'Нет связи с MQTT',
        'MQTT выключен',
      ]);
      await page.fill('#showNumber', '000123');
      await page.click('#sendNumber');
      await page.waitForFunction(
        () => Array.from(document.querySelectorAll('.tube b'), (n) => n.textContent).join('') === '000123',
      );
      await page.click('#startTimer');
      await page.waitForFunction(() => !document.querySelector('#stopTimer').disabled);
      await page.click('#stopTimer');
      await page.click('#startWatch');
      await page.waitForFunction(() => !document.querySelector('#pauseWatch').disabled);
      await page.click('#pauseWatch');
      await page.waitForFunction(() => live.paused);
      await page.click('#stopWatch');
      await page.fill('#alarmTime', '09:27');
      await page.click('#schedule');
      await page.waitForFunction(() => demo.settings.alarmEnabled && demo.settings.alarmMinute === 27);
      await page.click('#unschedule');
      await page.waitForFunction(() => !demo.settings.alarmEnabled);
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
      await page.waitForSelector('#markers button');
      await page.evaluate(async () => {
        demo.status.weatherAt = 42;
        demo.stations[1].name = 'Updated station';
        await refresh();
      });
      await page.waitForFunction(() =>
        document.querySelector('#places').textContent.includes('Updated station'),
      );
      assert((await page.locator('#stationSummary').innerText()).includes('10 км'));
      assert.equal(await page.locator('#narodmon #radar').count(), 1);
      assert.doesNotMatch(await page.innerText('#narodmon'), /даже в резерве/);
      assert(await page.isHidden('#raw'));
      await page.click('#narodmon #response summary');
      assert(await page.isVisible('#raw'));
      await page.evaluate(() => {
        state.pressureLookup = true;
        state.values[2] = { station: 42, pressureSource: 'lookup', age: 480, v: 771.4 };
        update();
      });
      assert.match(await page.innerText('#details'), /771,4 мм рт. ст. · Отдельный барометр № 42 · 8 мин/);
      await page.evaluate(() => {
        state.pressureLookup = false;
        state.pressureNext = true;
        state.values[2] = {};
        update();
      });
      assert.match(await page.innerText('#details'), /Ищем барометр/);
      await page.evaluate(() => refresh());
      assert.equal(await page.locator('#weatherChoice optgroup option').count(), 79);
      assert.equal(await page.locator('#observations .card').count(), 1);
      assert.match(await page.innerText('#observations'), /Самара ОГМС/);
      assert.match(
        await page.innerText('#observations'),
        /Давление\s+763,6 мм рт\. ст\. \(\+3,6\) · \d\d:\d\d ✓/,
      );
      assert(await page.isVisible('#raw'));
      await page.click('#response summary');
      assert(await page.isHidden('#raw'));
      const rawStation = await page.evaluate(() =>
        observations([{ id: 46, values: [{}, {}, { v: 760, at: state.epoch, pa: 101330, raw: true }] }]),
      );
      assert.match(rawStation, /Давление<\/dt><dd>760,0 мм рт\. ст\. · \d\d:\d\d<\/dd>/);
      assert.equal(rawStation.match(/760,0/g).length, 1);
      const addSource = async (id) => {
        await page.selectOption('#weatherChoice', String(id));
        await page.click('#addWeather');
      };
      const moveSource = (i, act) => page.click('[data-priority="' + i + '"][data-action="' + act + '"]');
      const saveSources = async (ids) => {
        await page.click('button.primary');
        await page.waitForFunction(
          (order) => !working && JSON.stringify(demo.settings.weatherOrder) === JSON.stringify(order),
          ids,
        );
      };
      await page.fill('#ugmsHeight', '120');
      await page.fill('#ugmsPoll', '15');
      await page.fill('#ugmsTtl', '75');
      await addSource(45);
      await moveSource(2, 'up');
      await moveSource(1, 'up');
      await saveSources([45, 54, 'narodmon']);
      assert.equal(await page.evaluate(() => state.values[2].ugms), 45);
      assert.match(await page.locator('#observations .card').first().innerText(), /Давление\s+.*\(−/);
      assert.equal(await page.evaluate(() => state.values[1].ugms), 54);
      assert.equal(await page.inputValue('#ugmsHeight'), '120');
      assert.equal(await page.inputValue('#ugmsPoll'), '15');
      assert.equal(await page.inputValue('#ugmsTtl'), '75');
      await moveSource(1, 'remove');
      await saveSources([45, 'narodmon']);
      assert.equal(await page.evaluate(() => state.values[1].station), 101);
      await moveSource(0, 'down');
      await addSource(46);
      await saveSources(['narodmon', 45, 46]);
      assert.equal(await page.evaluate(() => state.values[2].station), 101);
      assert.match(await page.innerText('#observations'), /Богатое/);
      await moveSource(1, 'remove');
      await moveSource(0, 'remove');
      await saveSources([46]);
      assert.equal(await page.innerText('#stationSummary'), 'Опрос выключен');
      assert.equal(await page.evaluate(() => state.values[2].ugms), 46);
      await addSource('mqtt');
      await page.selectOption('#wxFeed2', '1');
      await moveSource(1, 'up');
      await saveSources(['mqtt', 46]);
      assert.equal(await page.evaluate(() => state.values[2].mqtt), 1);
      await moveSource(0, 'remove');
      await moveSource(0, 'remove');
      await saveSources([]);
      assert.equal(await page.evaluate(() => state.values[0].v), undefined);
      await addSource('narodmon');
      await saveSources(['narodmon']);
      assert.equal(await page.locator('#observations .card').count(), 0);
      assert.equal(await page.inputValue('#requiredSensor'), '1');
      assert.equal(await page.locator('#places button').count(), 4);
      for (const [sensor, count] of [
        ['0', 5],
        ['3', 4],
        ['2', 3],
        ['1', 4],
      ]) {
        await page.selectOption('#requiredSensor', sensor);
        await page.click('button.primary');
        await page.waitForFunction(
          ([type, n]) =>
            !working &&
            demo.settings.requiredSensor === +type &&
            document.querySelectorAll('#places button').length === n,
          [sensor, count],
        );
        assert.equal(await page.inputValue('#requiredSensor'), sensor);
        assert.equal(await page.inputValue('#rule'), '1');
        assert.equal(
          (await page.locator('#places').getByText('Барометр', { exact: false }).count()) > 0,
          ['0', '3'].includes(sensor),
        );
      }
      if (await page.isHidden('#raw')) await page.click('#response summary');
      const popup = page.waitForEvent('popup');
      await page.locator('#raw').click();
      const raw = await popup;
      await raw.waitForLoadState();
      assert.match(await raw.locator('body').innerText(), /HTTP 200[\s\S]*"devices"[\s\S]*Метеопост/);
      await raw.close();
      await page.locator('#places [data-place="2"]').click();
      assert.equal(await page.evaluate(() => mapState.lat), 53.158);
      await page.click('#zoomIn');
      await page.click('#zoomOut');
      await page.click('#centerMap');
      await page.click('#locate');
      await page.locator('#radar').click({ position: { x: 105, y: 108 } });
      assert.notEqual(+(await page.inputValue('#lat')), 53.2);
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
      const beforeSsid = await page.inputValue('#ssid');
      await page.fill('#compareSsid', 'Test & <b>WiFi</b>');
      await page.click('#measureWifi');
      await page.waitForFunction(() =>
        document.querySelector('#signalResult').textContent.includes('14 дБ слабее'),
      );
      assert.equal(await page.locator('#signalResult b').count(), 0);
      assert.equal(await page.evaluate(() => dirty), false);
      assert.equal(await page.inputValue('#ssid'), beforeSsid);
      assert(await page.isDisabled('#admin'));
      await page.click('#adminEnabled');
      assert(!(await page.isDisabled('#admin')));
      await page.click('#adminEnabled');
      await page.locator('#zone').selectOption('15');
      await page.locator('button.primary').click();
      await page.waitForFunction(() => demo.settings.zone === 15, null, { timeout: 3000 });
      await page.locator('[data-tab="3"]').click();
      assert.equal(await page.locator('#feedList .feed').count(), 2);
      await page.click('#addFeed');
      assert.equal(await page.locator('#feedList .feed').count(), 3);
      await page.click('[data-remove="2"]');
      assert.equal(await page.locator('#feedList .feed').count(), 2);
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
      await page.goto(pathToFileURL(path.resolve('build/ESPNixie-demo.html')).href + '?offline#ap');
      await page.waitForSelector('#fromPhone');
      assert.equal(await page.inputValue('#ssid'), '');
      assert.equal(await page.inputValue('#admin'), '');
      assert(await page.isDisabled('#compareSsid'));
      await page.click('#fromPhone');
      await page.waitForFunction(() => !working && demo.status.timeSource === 'browser');
      assert(await page.evaluate(() => Math.abs(Date.now() / 1000 - demo.status.epoch) < 3));
      await page.selectOption('#zone', '15');
      await page.fill('#wall', '2026-03-29T02:30');
      await page.click('#setWall');
      await page.waitForFunction(() => document.querySelector('#msg').textContent.includes('летнее время'));
      assert.equal(await page.evaluate(() => demo.status.timeSource), 'browser');
      await page.fill('#wall', '2026-06-08T10:20:30');
      await page.click('#setWall');
      await page.waitForFunction(() => !working && demo.status.timeSource === 'manual');
      assert.equal(await page.evaluate(() => demo.status.utc), 120);
      assert(
        Math.abs((await page.evaluate(() => demo.status.epoch)) - Date.parse('2026-06-08T08:20:30Z') / 1000) <
          2,
      );
      assert.equal(await page.evaluate(() => demo.settings.ssid), '');
      assert.ok(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth));
      const imported = await page.evaluate(() => ({
        ...demo.settings,
        ssid: 'fixture',
        base: '',
        admin: 'sample-admin',
        key: 'fake-key',
      }));
      delete imported.requiredSensor;
      await page.setInputFiles('#importFile', {
        name: 'sample.local.json',
        mimeType: 'application/json',
        buffer: Buffer.from(JSON.stringify({ format: 'ESPNixie/2', settings: imported })),
      });
      page.once('dialog', (d) => d.accept());
      await page.click('#restore');
      await page.waitForFunction(() => !working && demo.settings.ssid === 'fixture');
      assert.equal(await page.evaluate(() => demo.settings.requiredSensor), 1);
      assert.equal(await page.evaluate(() => demo.settings.base), 'home/espnixie-demo');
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

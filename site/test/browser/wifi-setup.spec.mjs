import fs from "node:fs/promises";
import {test, expect} from "@playwright/test";

const html = await fs.readFile(new URL("../../../firmware/esp32/main/wifi_setup.html", import.meta.url), "utf8");

test("phone setup sends the entered credentials and shows a successful connection", async ({page}) => {
  let posted;
  await page.route("http://192.168.4.1/**", async route => {
    if (route.request().url().includes("/api/scan")) await route.fulfill({json:{scanning:false,scanned:true,networks:[]}});
    else if (route.request().url().endsWith("/api/setup")) {
      if (route.request().method() === "POST") posted = route.request().postDataJSON();
      await route.fulfill({json:{nonce:"session-nonce",ssid:"",server:"ws://hermes.local:8765/gadget",state:posted ? "connected" : "ready"}});
    } else await route.fulfill({contentType:"text/html",body:html});
  });
  await page.setViewportSize({width:390,height:844});
  await page.goto("http://192.168.4.1/");
  await page.getByLabel("Wi-Fi network name").fill("Kitchen network");
  await page.getByLabel("Wi-Fi password", {exact:true}).fill("a private password");
  await page.getByRole("button", {name:"Check connection and save"}).click();
  await expect(page.getByRole("status")).toContainText("Wi-Fi connected and settings saved");
  expect(posted).toEqual({nonce:"session-nonce",ssid:"Kitchen network",password:"a private password",server:"ws://hermes.local:8765/gadget"});
  await expect(page.getByLabel("Wi-Fi password", {exact:true})).toHaveValue("");
  expect(await page.evaluate(() => document.documentElement.scrollWidth)).toBe(390);
});

test("phone setup leaves the form available after a failed connection", async ({page}) => {
  let posted = false;
  await page.route("http://192.168.4.1/**", async route => {
    if (route.request().url().includes("/api/scan")) await route.fulfill({json:{scanning:false,scanned:true,networks:[]}});
    else if (route.request().url().endsWith("/api/setup")) {
      if (route.request().method() === "POST") posted = true;
      await route.fulfill({json:{nonce:"session-nonce",ssid:"Kitchen",server:"ws://host/gadget",state:posted ? "failed" : "ready"}});
    } else await route.fulfill({contentType:"text/html",body:html});
  });
  await page.goto("http://192.168.4.1/");
  await page.getByRole("button", {name:"Check connection and save"}).click();
  await expect(page.getByRole("status")).toContainText("Previous settings were kept");
  await expect(page.getByRole("button", {name:"Check connection and save"})).toBeEnabled();
});

test("phone setup lists nearby networks and shows the password as typed", async ({page}) => {
  let posted, scans = 0;
  await page.route("http://192.168.4.1/**", async route => {
    const url = route.request().url();
    if (url.includes("/api/scan")) {
      // The gadget is still scanning on the first poll, then has the list.
      scans += 1;
      await route.fulfill({json:scans === 1 ? {scanning:true,scanned:false,networks:[]}
        : {scanning:false,scanned:true,networks:[{ssid:"Kitchen",rssi:-48,open:false},{ssid:"Cafe",rssi:-80,open:true}]}});
    } else if (url.endsWith("/api/setup")) {
      if (route.request().method() === "POST") posted = route.request().postDataJSON();
      await route.fulfill({json:{nonce:"n",ssid:"",server:"wss://host/gadget",state:posted ? "connected" : "ready"}});
    } else await route.fulfill({contentType:"text/html",body:html});
  });
  await page.setViewportSize({width:390,height:844});
  await page.goto("http://192.168.4.1/");
  const network = page.getByLabel("Wi-Fi network", {exact:true});
  await expect(network.locator("option")).toHaveCount(4);
  await expect(page.getByLabel("Wi-Fi network name")).toBeHidden();
  await page.getByRole("button", {name:"Check connection and save"}).click();
  await expect(page.getByRole("status")).toContainText("Choose your Wi-Fi network first");
  await network.selectOption("Kitchen");
  const password = page.getByLabel("Wi-Fi password", {exact:true});
  await expect(password).toHaveAttribute("type", "text");
  await password.fill("visible secret");
  await page.getByRole("button", {name:"Check connection and save"}).click();
  await expect(page.getByRole("status")).toContainText("Wi-Fi connected and settings saved");
  expect(posted).toEqual({nonce:"n",ssid:"Kitchen",password:"visible secret",server:"wss://host/gadget"});
  await network.selectOption({label:"Other network..."});
  await expect(page.getByLabel("Wi-Fi network name")).toBeVisible();
  expect(await page.evaluate(() => document.documentElement.scrollWidth)).toBe(390);
});

test("phone setup keeps polling through a dropped scan request", async ({page}) => {
  let scans = 0;
  await page.route("http://192.168.4.1/**", async route => {
    const url = route.request().url();
    if (url.includes("/api/scan")) {
      scans += 1;
      if (scans === 1) await route.abort("connectionreset");  // the radio left the channel
      else await route.fulfill({json:{scanning:false,scanned:true,networks:[{ssid:"Kitchen",rssi:-60,open:false}]}});
    } else if (url.endsWith("/api/setup")) await route.fulfill({json:{nonce:"n",ssid:"Kitchen",server:"",state:"ready"}});
    else await route.fulfill({contentType:"text/html",body:html});
  });
  await page.goto("http://192.168.4.1/");
  await expect(page.getByLabel("Wi-Fi network", {exact:true})).toHaveValue("Kitchen");
  await expect(page.getByLabel("Wi-Fi network name")).toBeHidden();
});

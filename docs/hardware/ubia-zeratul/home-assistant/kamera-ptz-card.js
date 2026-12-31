/*
 * kamera-ptz-card: plynne sterowanie glowica kamery ONVIF.
 * Przytrzymanie strzalki obraca kamere, puszczenie zatrzymuje.
 * Krotkie klikniecie robi jeden maly krok.
 * "Sluchaj" wlacza dzwiek z kamery, "Mow" wysyla mikrofon do jej glosnika
 * (przegladarka daje mikrofon tylko stronie otwartej przez https).
 *
 * type: custom:kamera-ptz-card
 * entity: camera.xxx
 * krok: 0.05         (dlugosc ruchu po kliknieciu, 0-1)
 * predkosc: 0.5      (0-1)
 * preset_dom: PresetToken_0
 * preset_zapisz_dom: PresetToken_98             (kamera zapisuje biezace miejsce i zoom jako domek)
 * szybkosc: input_select.xxx                    (Wolna, Średnia, Szybka: wspolna dla wszystkich urzadzen)
 * sledzenie: input_select.xxx                  (Wyłączone, Czuwa, Śledzi, Błąd: stan zglaszany przez kamere)
 * oszczedzanie: input_select.xxx               (Wyłączone, Czuwa, Na kablu, Śpi: stan zglaszany przez kamere)
 * skan: input_text.xxx                         (off albo procent: kamera uczy sie ostrosci w calym zakresie)
 * https_ha: https://nazwa.tailnet.ts.net       (ten sam Home Assistant przez https)
 * rozmowa: https://adres-kamery/preview.html   (gdy https_ha jest nieosiagalne)
 */
const PRZYTRZYMANIE_MS = 250; // krocej = klikniecie
const KROK_ZOOMU = 0.1;
const SZYBKOSCI = [
  ["Wolna", 99, "mdi:speedometer-slow"],
  ["Średnia", 100, "mdi:speedometer-medium"],
  ["Szybka", 101, "mdi:speedometer"],
];

// stan: [napis, przycisk podswietlony]
const SLEDZENIE = {
  Wyłączone: ["Śledzenie wył.", false],
  Czuwa: ["Śledzenie wł.", true],
  Śledzi: ["Śledzi osobę", true],
  Błąd: ["Błąd śledzenia", false],
};

const OSZCZEDZANIE = {
  Wyłączone: ["Oszczędz. wył.", false, "mdi:leaf-off"],
  Czuwa: ["Oszczędz. wł.", true, "mdi:leaf"],
  "Na kablu": ["Wł., na kablu", true, "mdi:power-plug"],
  Śpi: ["Śpi, obudź", true, "mdi:sleep"],
};

class KameraPtzCard extends HTMLElement {
  setConfig(config) {
    if (!config.entity) throw new Error("Podaj entity kamery");
    this._c = { krok: 0.05, predkosc: 0.5, preset_dom: "PresetToken_0", preset_zapisz_dom: "PresetToken_98", ...config };
    this._rysuj();
    this._sprawdzHttps();
  }

  /* Sprawdzane z gory: okno wolno otworzyc tylko od razu po dotknieciu. */
  async _sprawdzHttps() {
    this._httpsDziala = false;
    if (!this._c.https_ha || window.isSecureContext) return;
    const stop = new AbortController();
    const zegar = setTimeout(() => stop.abort(), 6000);
    try {
      await fetch(`${this._c.https_ha}/manifest.json`, { mode: "no-cors", cache: "no-store", signal: stop.signal });
      this._httpsDziala = true;
    } catch (e) {
      // to urzadzenie nie jest w Tailscale
    } finally {
      clearTimeout(zegar);
    }
  }

  set hass(hass) {
    this._hass = hass;
    this._pokazSzybkosc();
    this._pokazSledzenie();
    this._pokazOszczedzanie();
    this._pokazSkan();
  }

  /* Kamera objezdza caly zakres i zapamietuje ostrosc. Zglasza procent albo "off". */
  _procentSkanu() {
    const s = this._hass && this._hass.states[this._c.skan];
    return s && /^\d+$/.test(s.state) ? Number(s.state) : null;
  }

  _pokazSkan() {
    if (!this._bSkan) return;
    const p = this._procentSkanu();
    const trwa = p !== null;
    if (this._czekaSkan && trwa === this._czekaSkan.trwa) return;
    if (this._czekaSkan) clearTimeout(this._czekaSkan.zegar);
    this._czekaSkan = null;
    this._bSkan.querySelector("span").textContent = trwa ? `Uczę się ostrości: ${p}% (dotknij, by przerwać)` : "Naucz ostrości od nowa";
    this._bSkan.classList.toggle("on", trwa);
    this._bSkan.setAttribute("aria-pressed", String(trwa));
  }

  _przelaczSkan() {
    if (this._czekaSkan) return;
    const trwa = this._procentSkanu() !== null;
    if (this._stanOszczedzania() === "Śpi") {
      this._info("Kamera śpi, najpierw ją obudź");
      return;
    }
    if (!trwa && !confirm("Kamera przez około 20 minut będzie się sama obracać i przybliżać po całym zakresie. Zacząć?")) return;
    this._bSkan.querySelector("span").textContent = trwa ? "Przerywam…" : "Zaczynam…";
    const zegar = setTimeout(() => {
      this._czekaSkan = null;
      this._pokazSkan();
      this._info("Kamera nie potwierdziła");
    }, 15000);
    this._czekaSkan = { trwa, zegar };
    this._ptz({ move_mode: "GotoPreset", preset: "PresetToken_106" });
  }

  _stanOszczedzania() {
    const s = this._hass && this._hass.states[this._c.oszczedzanie];
    return s && OSZCZEDZANIE[s.state] ? s.state : "Wyłączone";
  }

  _pokazOszczedzanie() {
    if (!this._bOszcz) return;
    const stan = this._stanOszczedzania();
    if (this._czekaOszcz && stan === this._czekaOszcz.stan) return;
    if (this._czekaOszcz) clearTimeout(this._czekaOszcz.zegar);
    this._czekaOszcz = null;
    const [napis, on, ikona] = OSZCZEDZANIE[stan];
    this._bOszcz.querySelector("ha-icon").setAttribute("icon", ikona);
    this._bOszcz.querySelector("span").textContent = napis;
    this._bOszcz.classList.toggle("on", on);
    this._bOszcz.setAttribute("aria-pressed", String(on));
  }

  /* Spiaca kamera nie slyszy polecen, wiec najpierw trzeba ja obudzic. */
  _zmienOszczedzanie() {
    if (this._czekaOszcz) return;
    const stan = this._stanOszczedzania();
    const spi = stan === "Śpi";
    const wlacz = stan === "Wyłączone";
    this._bOszcz.querySelector("span").textContent = spi ? "Budzę…" : wlacz ? "Włączam…" : "Wyłączam…";
    const zegar = setTimeout(() => {
      this._czekaOszcz = null;
      this._pokazOszczedzanie();
      this._info(spi ? "Kamera się nie obudziła" : "Kamera nie potwierdziła zmiany oszczędzania");
    }, spi ? 240000 : 15000);
    this._czekaOszcz = { stan, zegar };
    if (spi) {
      this._info("Budzenie trwa około minuty");
      this._hass.callService("ubia_standby", "wake", {}).catch(() => this._info("Nie udało się wysłać pobudki"));
    } else {
      this._ptz({ move_mode: "GotoPreset", preset: `PresetToken_${wlacz ? 104 : 105}` });
    }
  }

  _stanSledzenia() {
    const s = this._hass && this._hass.states[this._c.sledzenie];
    return s && SLEDZENIE[s.state] ? s.state : "Wyłączone";
  }

  _pokazSledzenie() {
    if (!this._bSledz) return;
    const stan = this._stanSledzenia();
    // Po dotknieciu czekamy, az kamera potwierdzi zmiane.
    if (this._czekaSledz && stan === this._czekaSledz.stan) return;
    if (this._czekaSledz) clearTimeout(this._czekaSledz.zegar);
    this._czekaSledz = null;
    const [napis, on] = SLEDZENIE[stan];
    this._bSledz.querySelector("span").textContent = napis;
    this._bSledz.classList.toggle("on", on);
    this._bSledz.setAttribute("aria-pressed", String(on));
  }

  /* Jedno dotkniecie wlacza, drugie wylacza. */
  _zmienSledzenie() {
    if (this._czekaSledz) return;
    const stan = this._stanSledzenia();
    const wlacz = stan === "Wyłączone" || stan === "Błąd";
    this._bSledz.querySelector("span").textContent = wlacz ? "Włączam…" : "Wyłączam…";
    const zegar = setTimeout(() => {
      this._czekaSledz = null;
      this._pokazSledzenie();
      this._info("Kamera nie potwierdziła zmiany śledzenia");
    }, 15000);
    this._czekaSledz = { stan, zegar };
    this._ptz({ move_mode: "GotoPreset", preset: `PresetToken_${wlacz ? 102 : 103}` });
  }

  _ktoraSzybkosc() {
    const s = this._c.szybkosc && this._hass.states[this._c.szybkosc];
    return Math.max(0, SZYBKOSCI.findIndex(([nazwa]) => nazwa === (s ? s.state : "Średnia")));
  }

  _pokazSzybkosc() {
    if (!this._bSzybkosc) return;
    const [nazwa, , ikona] = SZYBKOSCI[this._ktoraSzybkosc()];
    if (this._bSzybkosc.dataset.nazwa === nazwa) return;
    this._bSzybkosc.dataset.nazwa = nazwa;
    this._bSzybkosc.querySelector("ha-icon").setAttribute("icon", ikona);
    this._bSzybkosc.querySelector("span").textContent = `Obrót: ${nazwa.toLowerCase()}`;
  }

  /* Kolejne dotkniecie to kolejna szybkosc, po szybkiej znowu wolna. */
  _zmienSzybkosc() {
    const [nazwa, preset] = SZYBKOSCI[(this._ktoraSzybkosc() + 1) % SZYBKOSCI.length];
    if (this._c.szybkosc) {
      this._hass.callService("input_select", "select_option", { option: nazwa }, { entity_id: this._c.szybkosc });
    }
    this._ptz({ move_mode: "GotoPreset", preset: `PresetToken_${preset}` });
  }

  getCardSize() {
    return 4;
  }

  getGridOptions() {
    return { columns: 12, min_columns: 6 };
  }

  disconnectedCallback() {
    this._pusc();
    this._anulujZapis();
    if (this._czekaSledz) clearTimeout(this._czekaSledz.zegar);
    this._czekaSledz = null;
    if (this._czekaOszcz) clearTimeout(this._czekaOszcz.zegar);
    this._czekaOszcz = null;
    this._rozlacz();
  }

  /* Dzwiek idzie przez WebRTC Home Assistanta, osobno od obrazu. */
  async _polacz(mikrofon) {
    const hass = this._hass;
    const entity_id = this._c.entity;
    const p = { mikrofon, kandydaci: [] };
    this._pol = p;
    const { configuration } = await hass.callWS({ type: "camera/webrtc/get_client_config", entity_id });
    const pc = (p.pc = new RTCPeerConnection(configuration));
    const wyslij = (c) =>
      hass
        .callWS({ type: "camera/webrtc/candidate", entity_id, session_id: p.sesja, candidate: c.toJSON() })
        .catch(() => {});
    pc.onicecandidate = (e) => {
      if (!e.candidate) return;
      if (p.sesja) wyslij(e.candidate);
      else p.kandydaci.push(e.candidate);
    };
    pc.ontrack = (e) => {
      p.audio = new Audio();
      p.audio.srcObject = new MediaStream([e.track]);
      p.audio.muted = Boolean(mikrofon); // podczas mowienia bez wlasnego echa
      p.audio.play().catch(() => {});
    };
    pc.onconnectionstatechange = () => {
      if (pc.connectionState === "connected" && this._pol === p && mikrofon) {
        this._info("Mów teraz, kamera Cię odtwarza. Dotknij „Mów” ponownie, aby skończyć.");
      }
      if (pc.connectionState === "failed" && this._pol === p) {
        this._rozlacz();
        this._info("Dźwięk się rozłączył");
      }
    };
    if (mikrofon) pc.addTransceiver(mikrofon.getAudioTracks()[0], { direction: "sendrecv" });
    else pc.addTransceiver("audio", { direction: "recvonly" });
    await pc.setLocalDescription(await pc.createOffer());
    p.odepnij = await hass.connection.subscribeMessage(
      async (m) => {
        if (m.type === "session") {
          p.sesja = m.session_id;
          p.kandydaci.forEach(wyslij);
        } else if (m.type === "answer") {
          await pc.setRemoteDescription({ type: "answer", sdp: m.answer });
        } else if (m.type === "candidate") {
          pc.addIceCandidate(m.candidate).catch(() => {});
        } else if (m.type === "error" && this._pol === p) {
          this._rozlacz();
          this._info("Kamera nie przyjęła dźwięku");
        }
      },
      { type: "camera/webrtc/offer", entity_id, offer: pc.localDescription.sdp }
    );
    if (this._pol !== p) this._zamknij(p);
  }

  _zamknij(p) {
    if (p.odepnij) Promise.resolve(p.odepnij()).catch(() => {});
    if (p.mikrofon) p.mikrofon.getTracks().forEach((s) => s.stop());
    if (p.audio) p.audio.srcObject = null;
    if (p.pc) p.pc.close();
  }

  _rozlacz() {
    const p = this._pol;
    this._pol = null;
    this._tryb = "";
    if (p) this._zamknij(p);
    this._pokazDzwiek();
  }

  async _dzwiek(tryb) {
    const wylacz = this._tryb === tryb;
    this._rozlacz();
    this._info("");
    if (wylacz) return;
    if (tryb === "mow" && !(navigator.mediaDevices && navigator.mediaDevices.getUserMedia)) {
      if (this._httpsDziala) {
        window.open(this._c.https_ha + location.pathname, "_blank", "noopener");
        this._info("Otworzyłem Home Assistant przez https: zaloguj się i dotknij tam „Mów”.");
      } else if (this._c.rozmowa) {
        // Kamera ma wlasne https, wiec jej strona dostanie mikrofon.
        window.open(this._c.rozmowa, "_blank", "noopener");
        this._info("Rozmowa otworzyła się na stronie kamery: zaloguj się i przytrzymaj „Hold to Talk”.");
      } else {
        this._info("Mikrofon działa tylko, gdy Home Assistant jest otwarty przez https");
      }
      return;
    }
    this._tryb = tryb;
    this._pokazDzwiek();
    if (tryb === "mow") this._info("Łączę z głośnikiem kamery…");
    try {
      const mikrofon =
        tryb === "mow"
          ? await navigator.mediaDevices.getUserMedia({ audio: { echoCancellation: true, noiseSuppression: true } })
          : null;
      if (this._tryb !== tryb) {
        if (mikrofon) mikrofon.getTracks().forEach((s) => s.stop());
        return;
      }
      await this._polacz(mikrofon);
    } catch (e) {
      this._rozlacz();
      this._info(e && e.name === "NotAllowedError" ? "Brak zgody na mikrofon" : "Nie udało się włączyć dźwięku");
    }
  }

  _pokazDzwiek() {
    for (const [tryb, b] of Object.entries(this._bDzwiek || {})) {
      const on = this._tryb === tryb;
      b.classList.toggle("on", on);
      b.setAttribute("aria-pressed", String(on));
    }
  }

  _ptz(dane) {
    return this._hass
      .callService("onvif", "ptz", { speed: this._c.predkosc, ...dane }, { entity_id: this._c.entity })
      .then(() => this._info(""))
      .catch((e) => this._info(e && e.message ? e.message : "Kamera nie odpowiada"));
  }

  /* Drugie dotkniecie potwierdza, zeby przypadkiem nie nadpisac domku. */
  _zapiszDom() {
    if (!this._zapis) {
      this._bZapis.classList.add("on");
      this._bZapis.querySelector("span").textContent = "Dotknij ponownie";
      this._zapis = setTimeout(() => this._anulujZapis(), 5000);
      return;
    }
    this._anulujZapis();
    this._bZapis.disabled = true;
    this._bZapis.querySelector("span").textContent = "Zapisuję…";
    this._hass
      .callService("onvif", "ptz", { move_mode: "GotoPreset", preset: this._c.preset_zapisz_dom, speed: 0.5 }, { entity_id: this._c.entity })
      .then(() => {
        this._bZapis.querySelector("span").textContent = "Domek zapisany";
        setTimeout(() => this._anulujZapis(), 4000);
      })
      .catch(() => {
        this._anulujZapis();
        this._info("Nie udało się zapisać pozycji");
      })
      .finally(() => (this._bZapis.disabled = false));
  }

  _anulujZapis() {
    clearTimeout(this._zapis);
    this._zapis = null;
    if (!this._bZapis) return;
    this._bZapis.classList.remove("on");
    this._bZapis.querySelector("span").textContent = "Zapisz domek";
  }

  _info(tekst) {
    this._stan.textContent = tekst;
  }

  _wcisnij(kierunek, przycisk) {
    this._pusc();
    const ruch = { przycisk, kierunek, dlugi: false };
    this._ruch = ruch;
    przycisk.classList.add("on");
    ruch.start = setTimeout(() => {
      ruch.dlugi = true;
      // Kamera jedzie wtedy do konca zakresu, az dostanie Stop.
      ruch.wyslany = this._ptz({ ...kierunek, move_mode: "RelativeMove", distance: 1 });
    }, PRZYTRZYMANIE_MS);
  }

  _pusc(klik = false) {
    const ruch = this._ruch;
    if (!ruch) return;
    this._ruch = null;
    clearTimeout(ruch.start);
    ruch.przycisk.classList.remove("on");
    if (ruch.dlugi) {
      // Stop nie moze wyprzedzic ruchu, wiec czeka na jego przyjecie.
      ruch.wyslany.then(() => this._ptz({ move_mode: "Stop" }));
    } else if (klik) {
      this._ptz({ ...ruch.kierunek, move_mode: "RelativeMove", distance: ruch.kierunek.zoom ? KROK_ZOOMU : this._c.krok });
    }
  }

  _rysuj() {
    if (!this.shadowRoot) this.attachShadow({ mode: "open" });
    this.shadowRoot.innerHTML = `
      <style>
        ha-card { padding: 16px; }
        .siatka { display: grid; grid-template-columns: repeat(3, 1fr); gap: 10px; }
        button {
          height: 72px; border: none; border-radius: 14px; cursor: pointer;
          background: var(--secondary-background-color); color: var(--primary-text-color);
          touch-action: none; user-select: none; -webkit-user-select: none; -webkit-touch-callout: none;
        }
        button.on { background: var(--primary-color); color: var(--text-primary-color, #fff); }
        button:focus-visible { outline: 2px solid var(--primary-color); outline-offset: 2px; }
        ha-icon { --mdc-icon-size: 34px; pointer-events: none; }
        .sledz { display: flex; flex-direction: column; align-items: center; justify-content: center; gap: 4px; padding: 0 2px; font: inherit; font-size: 12px; line-height: 1.1; }
        .sledz ha-icon { --mdc-icon-size: 28px; }
        .ustawienia, .swiatla { display: grid; grid-template-columns: repeat(2, minmax(0, 1fr)); gap: 10px; margin-top: 10px; }
        .swiatla { margin-top: 16px; }
        .ustawienia .skan { grid-column: 1 / -1; }
        .ustawienia button, .swiatla button { padding: 0 6px; height: 52px; display: flex; align-items: center; justify-content: center; gap: 8px; font: inherit; font-size: 14px; }
        .ustawienia ha-icon, .swiatla ha-icon { --mdc-icon-size: 22px; }
        .opis { margin-top: 10px; font-size: 13px; color: var(--secondary-text-color); text-align: center; }
        .stan { color: var(--error-color); text-align: center; font-size: 13px; }
      </style>
      <ha-card>
        <div class="siatka"></div>
        <div class="ustawienia">
          <button class="zapis" title="Zapisz to miejsce jako domek"><ha-icon icon="mdi:home-edit"></ha-icon><span>Zapisz domek</span></button>
          <button class="szybkosc" title="Szybkość obracania strzałkami"><ha-icon></ha-icon><span></span></button>
          ${this._c.skan ? `<button class="skan" title="Kamera obejrzy cały zakres i zapamięta ostrość, żeby potem ustawiać ją od razu"><ha-icon icon="mdi:image-filter-center-focus"></ha-icon><span></span></button>` : ""}
        </div>
        <div class="swiatla"></div>
        <div class="opis">Przytrzymaj strzałkę lub lupę, a kamera obraca się lub przybliża do puszczenia. Kliknięcie to mały krok. Ostrość ustawia się na końcu.</div>
        <div class="stan" role="status"></div>
      </ha-card>`;
    this._stan = this.shadowRoot.querySelector(".stan");
    this._bZapis = this.shadowRoot.querySelector(".zapis");
    this._bZapis.addEventListener("click", () => this._zapiszDom());
    this._bSzybkosc = this.shadowRoot.querySelector(".szybkosc");
    this._bSzybkosc.addEventListener("click", () => this._zmienSzybkosc());
    this._bSkan = this.shadowRoot.querySelector(".skan");
    if (this._bSkan) this._bSkan.addEventListener("click", () => this._przelaczSkan());
    if (this._hass) this._pokazSzybkosc();
    this._pokazSkan();
    const siatka = this.shadowRoot.querySelector(".siatka");
    const pola = [
      ["Oddal", "mdi:magnify-minus", { zoom: "ZOOM_OUT" }],
      ["Góra", "mdi:arrow-up-bold", { tilt: "UP" }],
      ["Przybliż", "mdi:magnify-plus", { zoom: "ZOOM_IN" }],
      ["Lewo", "mdi:arrow-left-bold", { pan: "LEFT" }],
      ["Pozycja domowa", "mdi:home", null, { move_mode: "GotoPreset", preset: this._c.preset_dom }],
      ["Prawo", "mdi:arrow-right-bold", { pan: "RIGHT" }],
      this._c.sledzenie ? "sledzenie" : null,
      ["Dół", "mdi:arrow-down-bold", { tilt: "DOWN" }],
      this._c.oszczedzanie ? "oszczedzanie" : null,
    ];
    for (const pole of pola) {
      if (!pole) {
        siatka.appendChild(document.createElement("span"));
        continue;
      }
      if (pole === "sledzenie") {
        this._bSledz = document.createElement("button");
        this._bSledz.className = "sledz";
        this._bSledz.title = "Kamera sama podąża za osobą, a potem wraca na domek";
        this._bSledz.innerHTML = `<ha-icon icon="mdi:motion-sensor"></ha-icon><span></span>`;
        this._bSledz.addEventListener("click", () => this._zmienSledzenie());
        siatka.appendChild(this._bSledz);
        this._pokazSledzenie();
        continue;
      }
      if (pole === "oszczedzanie") {
        this._bOszcz = document.createElement("button");
        this._bOszcz.className = "sledz";
        this._bOszcz.title = "Na baterii kamera śpi, budzi się od ruchu, nagrywa i minutę po ostatnim ruchu znów zasypia";
        this._bOszcz.innerHTML = `<ha-icon></ha-icon><span></span>`;
        this._bOszcz.addEventListener("click", () => this._zmienOszczedzanie());
        siatka.appendChild(this._bOszcz);
        this._pokazOszczedzanie();
        continue;
      }
      const [nazwa, ikona, kierunek, jednorazowo] = pole;
      const b = document.createElement("button");
      b.setAttribute("aria-label", nazwa);
      b.title = nazwa;
      b.innerHTML = `<ha-icon icon="${ikona}"></ha-icon>`;
      if (kierunek) {
        b.addEventListener("pointerdown", (e) => {
          if (e.button) return;
          b.setPointerCapture(e.pointerId);
          this._wcisnij(kierunek, b);
        });
        b.addEventListener("pointerup", () => this._pusc(true));
        for (const z of ["pointercancel", "lostpointercapture", "blur"]) b.addEventListener(z, () => this._pusc());
        b.addEventListener("keydown", (e) => {
          if ((e.key === "Enter" || e.key === " ") && !e.repeat) this._wcisnij(kierunek, b);
        });
        b.addEventListener("keyup", (e) => {
          if (e.key === "Enter" || e.key === " ") this._pusc(true);
        });
      } else {
        b.addEventListener("click", () => this._ptz(jednorazowo));
      }
      b.addEventListener("contextmenu", (e) => e.preventDefault());
      siatka.appendChild(b);
    }
    // Swiatla sa w kamerze jako presety od 90 w gore.
    const swiatla = this.shadowRoot.querySelector(".swiatla");
    for (const [nazwa, ikona, nr] of [
      ["Białe światło", "mdi:lightbulb", 90],
      ["Noc: auto", "mdi:theme-light-dark", 92],
      ["Noc: włącz", "mdi:weather-night", 93],
      ["Noc: wyłącz", "mdi:weather-sunny", 94],
    ]) {
      const b = document.createElement("button");
      b.innerHTML = `<ha-icon icon="${ikona}"></ha-icon><span>${nazwa}</span>`;
      b.addEventListener("click", () => this._ptz({ move_mode: "GotoPreset", preset: `PresetToken_${nr}` }));
      swiatla.appendChild(b);
    }
    this._bDzwiek = {};
    for (const [nazwa, ikona, tryb] of [
      ["Słuchaj", "mdi:volume-high", "sluchaj"],
      ["Mów", "mdi:microphone", "mow"],
    ]) {
      const b = document.createElement("button");
      b.innerHTML = `<ha-icon icon="${ikona}"></ha-icon><span>${nazwa}</span>`;
      b.addEventListener("click", () => this._dzwiek(tryb));
      swiatla.appendChild(b);
      this._bDzwiek[tryb] = b;
    }
  }
}

customElements.define("kamera-ptz-card", KameraPtzCard);
/*
 * kamera-jakosc-card: dopoki widac te karte, kamera daje wybranemu obiektywowi
 * najwyzsza jakosc. Prosba jest odnawiana co minute i sama wygasa w kamerze.
 *
 * type: custom:kamera-jakosc-card
 * entity: camera.xxx   (kamera ONVIF z presetami)
 * obiektyw: 0          (0 = ruchomy, 1 = nieruchomy)
 */
class KameraJakoscCard extends HTMLElement {
  setConfig(config) {
    if (!config.entity) throw new Error("Podaj entity kamery");
    this._c = { obiektyw: 0, ...config };
    this.innerHTML = `<ha-card style="padding:12px 16px;display:flex;align-items:center;gap:10px">
      <ha-icon icon="mdi:quality-high"></ha-icon><span role="status">Włączam najwyższą jakość…</span></ha-card>`;
  }

  set hass(hass) {
    const pierwszy = !this._hass;
    this._hass = hass;
    if (pierwszy && this.isConnected) this._start();
  }

  getCardSize() {
    return 1;
  }

  getGridOptions() {
    return { columns: 12, min_columns: 6 };
  }

  connectedCallback() {
    this._widok = () => (document.hidden ? this._stop() : this._start());
    document.addEventListener("visibilitychange", this._widok);
    if (this._hass) this._start();
  }

  disconnectedCallback() {
    document.removeEventListener("visibilitychange", this._widok);
    this._stop();
  }

  _preset(nr) {
    return this._hass.callService(
      "onvif",
      "ptz",
      { move_mode: "GotoPreset", preset: `PresetToken_${nr}`, speed: 0.5 },
      { entity_id: this._c.entity }
    );
  }

  _start() {
    if (this._zegar || document.hidden) return;
    const popros = () =>
      this._preset(this._c.obiektyw ? 96 : 95)
        .then(() => this._napis("Najwyższa jakość włączona. Wraca do zwykłej po wyjściu z tego widoku."))
        .catch(() => this._napis("Kamera nie przyjęła zmiany jakości"));
    this._zegar = setInterval(popros, 60000);
    popros();
  }

  _stop() {
    if (!this._zegar) return;
    clearInterval(this._zegar);
    this._zegar = null;
    this._preset(97).catch(() => {});
  }

  _napis(tekst) {
    this.querySelector("span").textContent = tekst;
  }
}

customElements.define("kamera-jakosc-card", KameraJakoscCard);
window.customCards = window.customCards || [];
window.customCards.push({ type: "kamera-ptz-card", name: "Kamera PTZ", description: "Płynne sterowanie kamerą ONVIF" });
window.customCards.push({ type: "kamera-jakosc-card", name: "Jakość kamery", description: "Najwyższa jakość, dopóki karta jest widoczna" });

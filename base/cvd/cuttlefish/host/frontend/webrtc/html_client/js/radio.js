/*
 * Copyright (C) 2026 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

'use strict';

class RadioControlsController {
  #bandFilter = 'ALL';
  #syncBandToActive = true;
  #stations = [];
  #status = null;
  #editingStation = null;

  async init(description) {
    const hasHardwareFlag = Boolean(description?.hardware?.virtual_tuner);
    const hasService = hasHardwareFlag || await this.#probeService();
    if (!hasService) {
      return;
    }

    const radioBtn = document.getElementById('radio-modal-button');
    const radioModal = document.getElementById('radio-modal');
    radioBtn.style.display = 'block';
    radioBtn.disabled = false;

    createModalButton('radio-modal-button', 'radio-modal', 'radio-modal-close');
    // Anchor to the right of both control-panel columns (default + custom) and
    // below the top display info bar so the modal stays within the viewport.
    const customCol = document.getElementById('control-panel-custom-buttons');
    const customWidth =
        (customCol && getComputedStyle(customCol).display !== 'none') ?
        (customCol.offsetWidth + 12) : 0;
    radioModal.style.top = '68px';
    radioModal.style.left = (radioBtn.offsetWidth + 20 + customWidth) + 'px';

    radioBtn.addEventListener('click', () => {
      if (radioModal.style.display === 'block') {
        this.#syncBandToActive = true;
        this.refresh();
      }
    });

    document.getElementById('radio-refresh-btn')
        .addEventListener('click', () => this.refresh());
    document.getElementById('radio-add-station-btn')
        .addEventListener('click', () => this.openForm(null));
    document.getElementById('radio-form-cancel')
        .addEventListener('click', () => this.closeForm());
    document.getElementById('radio-form-save')
        .addEventListener('click', () => this.#saveForm());
    document.getElementById('radio-form-band')
        .addEventListener('change', () => {
          this.#syncFormBandFields();
          if (!this.#editingStation) {
            const freqInput = document.getElementById('radio-form-freq');
            if (['810', '225.648', '104.5'].includes(freqInput.value)) {
              const band = document.getElementById('radio-form-band').value;
              freqInput.value = this.#defaultFreqForBand(band);
            }
          }
        });

    document.querySelectorAll('#radio-band-filters button').forEach(btn => {
      btn.addEventListener('click', () => {
        this.#syncBandToActive = false;
        this.#setBandFilter(btn.dataset.band);
        this.#renderStations();
      });
    });

    await this.refresh();
  }

  #servicesUrl(suffix = '') {
    return new URL(`../services${suffix}`, window.location.href).toString();
  }

  async #probeService() {
    try {
      const resp = await fetch(this.#servicesUrl());
      if (!resp.ok) return false;
      const data = await resp.json();
      return Array.isArray(data.services) &&
          data.services.includes('VirtualTunerControlService');
    } catch (e) {
      return false;
    }
  }

  async #callRpc(method, reqObj = {}) {
    const url = this.#servicesUrl(`/VirtualTunerControlService/${method}`);
    const resp = await fetch(url, {
      method: 'POST',
      headers: {'Content-Type': 'application/json'},
      body: JSON.stringify(reqObj),
    });
    if (!resp.ok) {
      throw new Error(`${method} failed (${resp.status})`);
    }
    const raw = await resp.json();
    return typeof raw === 'string' ? JSON.parse(raw) : raw;
  }

  async refresh() {
    try {
      const [statusRes, stationsRes] = await Promise.all([
        this.#callRpc('GetStatus', {}),
        this.#callRpc('GetStations', {}),
      ]);
      this.#status = statusRes?.status || {};
      this.#stations = (stationsRes?.stations || []).map(s => ({
        band: s.band || 'AM',
        frequencyHz: s.frequencyHz || 0,
        hdSubchannel: s.hdSubchannel !== undefined ? Number(s.hdSubchannel) : null,
        dabSidExt: s.dabSidExt || 0,
        dabEnsemble: s.dabEnsemble || 0,
        programName: s.programName || s.rdsPs || 'Unnamed Station',
        rdsPs: s.rdsPs || s.programName || '',
        songArtist: s.songArtist || '',
        songTitle: s.songTitle || '',
        rdsRt: s.rdsRt || '',
        genre: s.genre || '',
        raw: s,
      }));
      if (this.#syncBandToActive) {
        this.#setBandFilter(this.#activeBand() || 'ALL');
      }
      this.#renderStatus();
      this.#renderStations();
    } catch (err) {
      console.error('Failed to refresh radio controls:', err);
      document.getElementById('radio-status-text').textContent =
          'Unable to reach VirtualTunerControlService';
    }
  }

  #activeBand() {
    if (!this.#status?.frequencyHz) {
      return null;
    }
    return this.#status.band || 'AM';
  }

  #setBandFilter(band) {
    const validBands = ['ALL', 'FM', 'AM', 'DAB'];
    this.#bandFilter = validBands.includes(band) ? band : 'ALL';
    document.querySelectorAll('#radio-band-filters button').forEach(b => {
      b.classList.toggle('active', b.dataset.band === this.#bandFilter);
    });
  }

  #defaultFreqForBand(band) {
    if (band === 'AM') return '810';
    if (band === 'DAB') return '225.648';
    return '104.5';
  }

  #formatFreq(band, freqHz, hdSubchannel) {
    if (band === 'AM') {
      const hd = hdSubchannel !== null ? ` HD${hdSubchannel + 1}` : '';
      return `AM ${Math.round(freqHz / 1000)} kHz${hd}`;
    }
    if (band === 'DAB') {
      return `DAB ${(freqHz / 1e6).toFixed(3)} MHz`;
    }
    const hd = hdSubchannel !== null ? ` HD${hdSubchannel + 1}` : '';
    return `FM ${(freqHz / 1e6).toFixed(1)} MHz${hd}`;
  }

  #effectiveStatusHd() {
    if (!this.#status) return null;
    if (this.#status.currentStation) {
      return this.#status.currentStation.hdSubchannel !== undefined ?
          Number(this.#status.currentStation.hdSubchannel) : null;
    }
    return this.#status.hdSubchannel !== undefined ?
        Number(this.#status.hdSubchannel) : null;
  }

  #isTunedStation(s) {
    if (!this.#status) return false;
    const curBand = this.#status.band || 'AM';
    const curFreq = this.#status.frequencyHz || 0;
    const curHd = this.#effectiveStatusHd();
    if (!curFreq) return false;
    return s.band === curBand && s.frequencyHz === curFreq &&
        s.hdSubchannel === curHd;
  }

  #renderStatus() {
    const badge = document.getElementById('radio-status-badge');
    const text = document.getElementById('radio-status-text');
    const st = this.#status || {};
    const playing = Boolean(st.isPlaying);
    badge.textContent = playing ? 'Broadcasting' : 'Idle';
    badge.classList.toggle('playing', playing);

    const band = st.band || 'AM';
    const freq = st.frequencyHz || 0;
    const hd = this.#effectiveStatusHd();
    if (!freq) {
      text.textContent = 'No frequency tuned yet';
      return;
    }
    const curStation = st.currentStation;
    const label = curStation ?
        (curStation.programName || curStation.rdsPs || 'Station') :
        'Static (no station on carrier)';
    text.textContent = `${this.#formatFreq(band, freq, hd)} \u2014 ${label}`;
  }

  #renderStations() {
    const listEl = document.getElementById('radio-station-list');
    listEl.innerHTML = '';

    const filtered = this.#stations.filter(
        s => this.#bandFilter === 'ALL' || s.band === this.#bandFilter);

    if (filtered.length === 0) {
      const empty = document.createElement('div');
      empty.className = 'radio-empty';
      empty.textContent = 'No stations configured for this band.';
      listEl.appendChild(empty);
      return;
    }

    filtered.forEach(s => {
      const tuned = this.#isTunedStation(s);
      const row = document.createElement('div');
      row.className = 'radio-station-row' + (tuned ? ' tuned' : '');

      const info = document.createElement('div');
      info.className = 'radio-station-info';

      const topLine = document.createElement('div');
      topLine.className = 'radio-station-primary';

      const freqSpan = document.createElement('span');
      freqSpan.className = 'radio-station-freq';
      freqSpan.textContent =
          this.#formatFreq(s.band, s.frequencyHz, s.hdSubchannel);
      topLine.appendChild(freqSpan);

      const nameSpan = document.createElement('span');
      nameSpan.className = 'radio-station-name';
      nameSpan.textContent = s.programName;
      topLine.appendChild(nameSpan);

      if (tuned) {
        const chip = document.createElement('span');
        chip.className = 'radio-tuned-chip';
        chip.textContent = 'TUNED';
        topLine.appendChild(chip);
      }

      const subLine = document.createElement('div');
      subLine.className = 'radio-station-meta';
      const metaParts = [s.songArtist, s.songTitle].filter(Boolean);
      subLine.textContent = metaParts.length > 0 ?
          metaParts.join(' \u2014 ') :
          (s.rdsRt || 'No RDS song metadata');

      info.appendChild(topLine);
      info.appendChild(subLine);

      const actions = document.createElement('div');
      actions.className = 'radio-station-actions';

      const editBtn = document.createElement('button');
      editBtn.className = 'material-icons radio-row-btn';
      editBtn.title = 'Edit station & RDS metadata';
      editBtn.textContent = 'edit';
      editBtn.addEventListener('click', () => this.openForm(s));

      const delBtn = document.createElement('button');
      delBtn.className = 'material-icons radio-row-btn delete';
      delBtn.title = 'Remove station';
      delBtn.textContent = 'delete';
      delBtn.addEventListener('click', () => this.#removeStation(s));

      actions.appendChild(editBtn);
      actions.appendChild(delBtn);

      row.appendChild(info);
      row.appendChild(actions);
      listEl.appendChild(row);
    });
  }

  #syncFormBandFields() {
    const band = document.getElementById('radio-form-band').value;
    const freqLabel = document.getElementById('radio-form-freq-label');
    const freqInput = document.getElementById('radio-form-freq');
    const hdSelect = document.getElementById('radio-form-hd');
    if (band === 'AM') {
      freqLabel.textContent = 'Frequency (kHz)';
      freqInput.step = '10';
      hdSelect.disabled = false;
    } else if (band === 'DAB') {
      freqLabel.textContent = 'Frequency (MHz)';
      freqInput.step = '0.001';
      hdSelect.value = '';
      hdSelect.disabled = true;
    } else {
      freqLabel.textContent = 'Frequency (MHz)';
      freqInput.step = '0.1';
      hdSelect.disabled = false;
    }
  }

  openForm(station) {
    this.#editingStation = station;
    document.getElementById('radio-list-section').style.display = 'none';
    document.getElementById('radio-form-section').style.display = 'block';

    if (station) {
      document.getElementById('radio-form-title').textContent =
          `Edit Station (${this.#formatFreq(station.band, station.frequencyHz, station.hdSubchannel)})`;
      document.getElementById('radio-form-band').value = station.band;
      this.#syncFormBandFields();
      document.getElementById('radio-form-freq').value = station.band === 'AM' ?
          Math.round(station.frequencyHz / 1000) :
          (station.frequencyHz / 1e6);
      document.getElementById('radio-form-hd').value =
          station.hdSubchannel !== null ? String(station.hdSubchannel) : '';
      document.getElementById('radio-form-name').value = station.programName;
      document.getElementById('radio-form-artist').value = station.songArtist;
      document.getElementById('radio-form-title-input').value =
          station.songTitle;
      document.getElementById('radio-form-rt').value = station.rdsRt;
    } else {
      const defaultBand = this.#bandFilter !== 'ALL' ?
          this.#bandFilter : (this.#activeBand() || 'FM');
      document.getElementById('radio-form-title').textContent =
          'Add Broadcast Station';
      document.getElementById('radio-form-band').value = defaultBand;
      this.#syncFormBandFields();
      document.getElementById('radio-form-freq').value =
          this.#defaultFreqForBand(defaultBand);
      document.getElementById('radio-form-hd').value = '';
      document.getElementById('radio-form-name').value = 'KQED HD';
      document.getElementById('radio-form-artist').value = '';
      document.getElementById('radio-form-title-input').value = '';
      document.getElementById('radio-form-rt').value = '';
    }
  }

  closeForm() {
    this.#editingStation = null;
    document.getElementById('radio-form-section').style.display = 'none';
    document.getElementById('radio-list-section').style.display = 'block';
  }

  async #saveForm() {
    const band = document.getElementById('radio-form-band').value;
    const rawFreq = parseFloat(document.getElementById('radio-form-freq').value);
    if (!Number.isFinite(rawFreq) || rawFreq <= 0) {
      showError('Enter a valid positive frequency', 3000);
      return;
    }
    const frequencyHz = band === 'AM' ?
        Math.round(rawFreq * 1000) :
        Math.round(rawFreq * 1e6);
    const hdVal = document.getElementById('radio-form-hd').value;
    const newHd = (hdVal !== '' && band !== 'DAB') ? parseInt(hdVal, 10) : null;
    const name =
        document.getElementById('radio-form-name').value.trim() || 'Station';
    const artist = document.getElementById('radio-form-artist').value.trim();
    const title =
        document.getElementById('radio-form-title-input').value.trim();
    const rt = document.getElementById('radio-form-rt').value.trim();

    const prev = this.#editingStation;
    const base = prev?.raw ? {...prev.raw} : {};
    const stationPayload = {
      ...base,
      band,
      frequencyHz,
      programName: name,
      rdsPs: name,
      songArtist: artist,
      songTitle: title,
      rdsRt: rt,
    };
    if (newHd !== null) {
      stationPayload.hdSubchannel = newHd;
    } else {
      delete stationPayload.hdSubchannel;
    }

    try {
      await this.#callRpc('UpsertStation', {station: stationPayload});
      if (prev && (prev.band !== band || prev.frequencyHz !== frequencyHz ||
                   (prev.hdSubchannel ?? 0) !== (newHd ?? 0))) {
        await this.#callRpc('RemoveStation', {
          band: prev.band,
          frequencyHz: prev.frequencyHz,
          hdSubchannel: prev.hdSubchannel ?? 0,
          ...(prev.dabSidExt ? {dabSidExt: prev.dabSidExt} : {}),
        });
      }
      if (this.#bandFilter !== 'ALL' && this.#bandFilter !== band) {
        this.#syncBandToActive = false;
        this.#setBandFilter(band);
      }
      this.closeForm();
      showInfo(
          `Saved ${this.#formatFreq(band, frequencyHz, newHd)}`, 2500);
      await this.refresh();
    } catch (err) {
      showError(`Failed to save station: ${err.message}`, 4000);
    }
  }

  async #removeStation(station) {
    const payload = {
      band: station.band,
      frequencyHz: station.frequencyHz,
      hdSubchannel: station.hdSubchannel ?? 0,
    };
    if (station.dabSidExt) {
      payload.dabSidExt = station.dabSidExt;
    }
    try {
      await this.#callRpc('RemoveStation', payload);
      showInfo(
          `Removed ${this.#formatFreq(station.band, station.frequencyHz, station.hdSubchannel)}`,
          2500);
      await this.refresh();
    } catch (err) {
      showError(`Failed to remove station: ${err.message}`, 4000);
    }
  }
}

let radioControlsController = null;
function initRadioControls(description) {
  radioControlsController = new RadioControlsController();
  radioControlsController.init(description);
  window.radioControlsController = radioControlsController;
}

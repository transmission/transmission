/* @license This file Copyright © Mnemosyne LLC.
   It may be used under GPLv2 (SPDX: GPL-2.0-only), GPLv3 (SPDX: GPL-3.0-only),
   or any future license endorsed by Mnemosyne LLC.
   License text can be found in the licenses/ folder. */

import { AlertDialog } from './alert-dialog.js';
import { Formatter } from './formatter.js';
import { getErrorMessage, RPC } from './remote.js';
import {
  createDialogContainer,
  deepEqual,
  icon,
  makeUUID,
  newOpts,
} from './utils.js';

// iPadOS can report a desktop Mac user agent, so also check for touch support.
const ua = navigator.userAgent;
const is_apple_touch =
  /iPad|iPhone|iPod/.test(ua) ||
  (/Macintosh/.test(ua) && navigator.maxTouchPoints > 1);
// https://github.com/transmission/transmission/pull/6320#issuecomment-1896968904
// https://caniuse.com/input-file-accept
const can_use_input_accept = !is_apple_touch;

export class OpenDialog extends EventTarget {
  constructor(controller, remote, url = '', files = null) {
    super();

    this.controller = controller;
    this.remote = remote;

    this.elements = this._create(url);
    this.elements.dismiss.addEventListener('click', () => this._onDismiss());
    this.elements.confirm.addEventListener('click', () => this._onConfirm());
    document.body.append(this.elements.root);
    if (files) {
      this.elements.file_input.files = files;
    }
    this.update_favorites = () => this._updateFavorites();
    controller.addEventListener('session-change', this.update_favorites);
    this._updateFavorites();
    this._updateFreeSpaceInAddDialog();
    this.elements.url_input.focus();
  }

  close() {
    if (!this.closed) {
      clearInterval(this.interval);
      this.controller.removeEventListener(
        'session-change',
        this.update_favorites,
      );

      this.elements.root.remove();
      this.dispatchEvent(new Event('close'));

      for (const key of Object.keys(this)) {
        delete this[key];
      }
      this.closed = true;
    }
  }

  _onDismiss() {
    this.close();
  }

  _updateFreeSpaceInAddDialog() {
    const path = this.elements.folder_input.value;
    this.remote.getFreeSpace(path, (dir, bytes) => {
      if (!this.closed) {
        this.elements.freespace.textContent =
          bytes > 0 ? `${Formatter.size(bytes)} Free` : '';
      }
    });
  }

  _updateFavorites() {
    const favorites = this.controller.session_properties.download_dir_favorites;
    if (deepEqual(this.favorites, favorites)) {
      return;
    }
    this.favorites = favorites;
    const { favorites_select } = this.elements;
    favorites_select.replaceChildren();
    newOpts(
      favorites_select,
      null,
      favorites.map((path) => [path, path]),
    );
    this._updateFavoriteButton();
  }

  _updateFavoriteButton() {
    const { favorite_button, favorites_select, folder_input } = this.elements;
    favorites_select.value = folder_input.value;
    favorite_button.setAttribute(
      'aria-pressed',
      this.favorites.includes(folder_input.value),
    );
  }

  _toggleFavorite() {
    const path = this.elements.folder_input.value;
    const { favorites } = this;
    const updated = favorites.includes(path)
      ? favorites.filter((favorite) => favorite !== path)
      : [...favorites, path];
    this.controller.session_properties.download_dir_favorites = updated;
    this._updateFavorites();
    this.remote.savePrefs({ download_dir_favorites: updated });
  }

  _onConfirm() {
    const { controller, elements, remote } = this;
    const { file_input, folder_input, start_input, url_input } = elements;
    const paused = !start_input.checked;
    const destination = folder_input.value.trim();

    for (const file of file_input.files) {
      const reader = new FileReader();
      reader.addEventListener('load', (e) => {
        const contents = e.target.result;
        const key = 'base64,';
        const index = contents.indexOf(key);
        if (index === -1) {
          return;
        }
        const o = {
          id: 'webui',
          jsonrpc: RPC._JsonRpcVersion,
          method: 'torrent_add',
          params: {
            download_dir: destination,
            metainfo: contents.slice(Math.max(0, index + key.length)),
            paused,
          },
        };
        remote.sendRequest(o, (response) => {
          const message = getErrorMessage(response);
          if (message !== null) {
            alert(`Error adding "${file.name}": ${message}`);
            controller.setCurrentPopup(
              new AlertDialog({
                heading: `Error adding "${file.name}"`,
                message,
              }),
            );
          }
        });
      });
      reader.readAsDataURL(file);
    }

    let url = url_input.value.trim();
    if (url.length > 0) {
      if (/^[\da-f]{40}$/i.test(url)) {
        url = `magnet:?xt=urn:btih:${url}`;
      }
      const o = {
        id: 'webui',
        jsonrpc: RPC._JsonRpcVersion,
        method: 'torrent_add',
        params: {
          download_dir: destination,
          filename: url,
          paused,
        },
      };
      remote.sendRequest(o, (payload) => {
        const message = getErrorMessage(payload);
        if (message !== null) {
          controller.setCurrentPopup(
            new AlertDialog({
              heading: `Error adding "${url}"`,
              message,
            }),
          );
        }
      });
    }

    this._onDismiss();
  }

  _create(url) {
    const elements = createDialogContainer();
    const { confirm, root, heading, workarea } = elements;

    root.classList.add('open-torrent');
    heading.textContent = 'Add Torrents';
    confirm.textContent = 'Add';

    let input_id = makeUUID();
    let label = document.createElement('label');
    label.setAttribute('for', input_id);
    label.textContent = 'Please select torrent files to add:';
    workarea.append(label);

    let input = document.createElement('input');
    input.type = 'file';
    input.name = 'torrent-files[]';
    input.id = input_id;
    input.multiple = true;
    if (can_use_input_accept) {
      input.accept = '.torrent,application/x-bittorrent';
    }
    workarea.append(input);
    elements.file_input = input;

    input_id = makeUUID();
    label = document.createElement('label');
    label.setAttribute('for', input_id);
    label.textContent = 'Or enter a URL:';
    workarea.append(label);

    input = document.createElement('input');
    input.type = 'url';
    input.id = input_id;
    input.value = url;
    workarea.append(input);
    elements.url_input = input;

    input_id = makeUUID();
    label = document.createElement('label');
    label.id = 'add-dialog-folder-label';
    label.for = input_id;
    label.textContent = 'Destination folder: ';
    workarea.append(label);

    const freespace = document.createElement('span');
    freespace.id = 'free-space-text';
    label.append(freespace);
    workarea.append(label);
    elements.freespace = freespace;

    input = document.createElement('input');
    input.type = 'text';
    input.id = 'add-dialog-folder-input';
    input.addEventListener('change', () => {
      this._updateFreeSpaceInAddDialog();
      this._updateFavoriteButton();
    });
    input.addEventListener('input', () => this._updateFavoriteButton());
    input.value = this.controller.session_properties.download_dir;
    const folder = document.createElement('div');
    folder.classList.add('destination-folder');
    folder.addEventListener('keyup', (event_) => {
      if (event_.key === 'Enter' && event_.target !== input) {
        event_.stopPropagation();
      }
    });
    folder.append(input);
    workarea.append(folder);
    elements.folder_input = input;

    const select = document.createElement('select');
    select.setAttribute('aria-label', 'Favorite download folders');
    select.addEventListener('keydown', (event_) => {
      if (event_.key.length === 1) {
        event_.stopPropagation();
      }
    });
    select.addEventListener('change', () => {
      input.value = select.value;
      input.dispatchEvent(new Event('change'));
    });
    folder.append(select);
    elements.favorites_select = select;

    const star = document.createElement('button');
    star.setAttribute('aria-label', 'Favorite download folder');
    const svg = icon.star();
    svg.setAttribute('aria-hidden', 'true');
    star.append(svg);
    star.addEventListener('click', () => this._toggleFavorite());
    folder.append(star);
    elements.favorite_button = star;

    const checkarea = document.createElement('div');
    workarea.append(checkarea);

    const check = document.createElement('input');
    check.type = 'checkbox';
    check.id = 'auto-start-check';
    check.checked = this.controller.shouldAddedTorrentsStart();
    checkarea.append(check);
    elements.start_input = check;

    label = document.createElement('label');
    label.id = 'auto-start-label';
    label.setAttribute('for', check.id);
    label.textContent = 'Start when added';
    checkarea.append(label);

    return elements;
  }
}

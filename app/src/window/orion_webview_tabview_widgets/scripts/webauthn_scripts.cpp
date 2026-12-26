#include "webauthn_scripts.h"

namespace orion::gtk {

std::string
get_webauthn_bridge_script()
{
    return R"JS(
(() => {
  'use strict';

  const loc = window.location;
  if (!loc) return;
  const isSecureLocalhost = loc.protocol === 'http:' && loc.hostname === 'localhost';
  if (loc.protocol !== 'https:' && !isSecureLocalhost) return;

  // Allow top-level documents and same-origin iframes (cross-origin iframes need explicit policy).
  let isCrossOriginFrame = false;
  if (window.top !== window) {
    try {
      isCrossOriginFrame = (window.top.location.origin !== loc.origin);
    } catch (_) {
      isCrossOriginFrame = true;
    }
    if (isCrossOriginFrame) return;
  }

  const handlers = window.webkit && window.webkit.messageHandlers;
  if (!handlers || !handlers.orionWebAuthn) return;

  const installedKey = Symbol.for('orion.webauthn.installed');
  if (window[installedKey]) return;
  Object.defineProperty(window, installedKey, { value: true, configurable: false });

  const rawPostMessage = handlers.orionWebAuthn.postMessage.bind(handlers.orionWebAuthn);

  function postMessage(payload) {
    return Promise.resolve()
      .then(() => rawPostMessage(payload))
      .then((reply) => {
        if (typeof reply === 'string') {
          return JSON.parse(reply);
        }
        return reply;
      });
  }

  function toUint8Array(source) {
    if (!source) return null;
    if (source instanceof ArrayBuffer ||
        Object.prototype.toString.call(source) === '[object ArrayBuffer]') {
      return new Uint8Array(source);
    }
    if (ArrayBuffer.isView(source)) {
      return new Uint8Array(source.buffer, source.byteOffset, source.byteLength);
    }
    return null;
  }

  function bufferSourceToBase64Url(source) {
    const bytes = toUint8Array(source);
    if (!bytes) return null;
    let binary = '';
    const chunkSize = 0x8000;
    for (let i = 0; i < bytes.length; i += chunkSize) {
      binary += String.fromCharCode.apply(null, bytes.subarray(i, i + chunkSize));
    }
    return btoa(binary).replace(/\+/g, '-').replace(/\//g, '_').replace(/=+$/, '');
  }

  function base64UrlToArrayBuffer(str) {
    if (typeof str !== 'string' || str.length === 0) {
      return new ArrayBuffer(0);
    }
    let b64 = str.replace(/-/g, '+').replace(/_/g, '/');
    const pad = (4 - (b64.length % 4)) % 4;
    if (pad) b64 += '='.repeat(pad);
    const binary = atob(b64);
    const bytes = new Uint8Array(binary.length);
    for (let i = 0; i < binary.length; i++) {
      bytes[i] = binary.charCodeAt(i);
    }
    return bytes.buffer;
  }

  class OrionCredential {
    constructor(id, type) {
      Object.defineProperties(this, {
        id: { value: id, enumerable: true, writable: false },
        type: { value: type, enumerable: true, writable: false },
      });
    }
    get [Symbol.toStringTag]() { return 'Credential'; }
  }

  class OrionAuthenticatorResponse {
    constructor(clientDataJSON) {
      Object.defineProperty(this, 'clientDataJSON', {
        value: clientDataJSON,
        enumerable: true,
        writable: false,
      });
    }
    get [Symbol.toStringTag]() { return 'AuthenticatorResponse'; }
  }

  class OrionAuthenticatorAssertionResponse extends OrionAuthenticatorResponse {
    constructor(clientDataJSON, authenticatorData, signature, userHandle) {
      super(clientDataJSON);
      Object.defineProperties(this, {
        authenticatorData: { value: authenticatorData, enumerable: true, writable: false },
        signature: { value: signature, enumerable: true, writable: false },
        userHandle: { value: userHandle, enumerable: true, writable: false },
      });
    }
    get [Symbol.toStringTag]() { return 'AuthenticatorAssertionResponse'; }
  }

  class OrionAuthenticatorAttestationResponse extends OrionAuthenticatorResponse {
    constructor(clientDataJSON, attestationObject, authenticatorData, publicKey, publicKeyAlgorithm, transports) {
      super(clientDataJSON);
      Object.defineProperties(this, {
        attestationObject: { value: attestationObject, enumerable: true, writable: false },
      });
      this._authenticatorData = authenticatorData;
      this._publicKey = publicKey || null;
      this._publicKeyAlgorithm = typeof publicKeyAlgorithm === 'number' ? publicKeyAlgorithm : -7;
      this._transports = Array.isArray(transports) ? transports.slice() : ['usb'];
    }
    get [Symbol.toStringTag]() { return 'AuthenticatorAttestationResponse'; }
    getTransports() { return this._transports.slice(); }
    getAuthenticatorData() { return this._authenticatorData; }
    getPublicKey() { return this._publicKey; }
    getPublicKeyAlgorithm() { return this._publicKeyAlgorithm; }
  }

  class OrionPublicKeyCredential extends OrionCredential {
    constructor(id, rawId, response, rawStrings, authenticatorAttachment, clientExtensionResults) {
      super(id, 'public-key');
      const attachment = authenticatorAttachment === 'cross-platform' ? 'cross-platform' : 'platform';
      Object.defineProperties(this, {
        rawId: { value: rawId, enumerable: true, writable: false },
        authenticatorAttachment: { value: attachment, enumerable: true, writable: false },
        response: { value: response, enumerable: true, writable: false },
      });
      this._rawStrings = rawStrings;
      this._clientExtensionResults = clientExtensionResults || {};
    }

    get [Symbol.toStringTag]() { return 'PublicKeyCredential'; }

    getClientExtensionResults() {
      return Object.assign({}, this._clientExtensionResults);
    }

    toJSON() {
      if (this.response instanceof OrionAuthenticatorAttestationResponse) {
        const respJson = {
          clientDataJSON: this._rawStrings.clientDataJSON,
          attestationObject: this._rawStrings.attestationObject,
          authenticatorData: this._rawStrings.authenticatorData,
          publicKeyAlgorithm: this.response.getPublicKeyAlgorithm(),
          transports: this.response.getTransports(),
        };
        if (this._rawStrings.publicKey) {
          respJson.publicKey = this._rawStrings.publicKey;
        }
        return {
          id: this.id,
          rawId: this.id,
          type: 'public-key',
          authenticatorAttachment: this.authenticatorAttachment,
          response: respJson,
          clientExtensionResults: this.getClientExtensionResults(),
        };
      }
      return {
        id: this.id,
        rawId: this.id,
        type: 'public-key',
        authenticatorAttachment: this.authenticatorAttachment,
        response: {
          clientDataJSON: this._rawStrings.clientDataJSON,
          authenticatorData: this._rawStrings.authenticatorData,
          signature: this._rawStrings.signature,
          userHandle: this._rawStrings.userHandle || null,
        },
        clientExtensionResults: this.getClientExtensionResults(),
      };
    }

    static isUserVerifyingPlatformAuthenticatorAvailable() {
      return Promise.resolve()
        .then(() => postMessage({ action: 'isAvailable' }))
        .then((res) => Boolean(res && res.available === true))
        .catch(() => false);
    }

    static isConditionalMediationAvailable() {
      return Promise.resolve(false);
    }

    static getClientCapabilities() {
      return OrionPublicKeyCredential.isUserVerifyingPlatformAuthenticatorAvailable()
        .then((avail) => ({
          conditionalCreate: false,
          conditionalGet: false,
          hybridTransport: false,
          passkeyPlatformAuthenticator: avail,
          userVerifyingPlatformAuthenticator: avail,
          relatedOrigins: false,
          signalAllAcceptedCredentials: false,
          signalCurrentUserDetails: false,
          signalUnknownCredential: false,
        }));
    }

    static parseRequestOptionsFromJSON(optionsJSON) {
      if (!optionsJSON || typeof optionsJSON !== 'object') {
        throw new TypeError('Invalid PublicKeyCredentialRequestOptionsJSON');
      }
      const out = {
        challenge: base64UrlToArrayBuffer(optionsJSON.challenge),
      };
      if (typeof optionsJSON.timeout === 'number') out.timeout = optionsJSON.timeout;
      if (typeof optionsJSON.rpId === 'string') out.rpId = optionsJSON.rpId;
      if (typeof optionsJSON.userVerification === 'string') {
        out.userVerification = optionsJSON.userVerification;
      }
      if (Array.isArray(optionsJSON.allowCredentials)) {
        out.allowCredentials = optionsJSON.allowCredentials.map((desc) => ({
          type: desc.type || 'public-key',
          id: base64UrlToArrayBuffer(desc.id),
          transports: Array.isArray(desc.transports) ? desc.transports.slice() : undefined,
        }));
      }
      if (optionsJSON.extensions && typeof optionsJSON.extensions === 'object') {
        out.extensions = optionsJSON.extensions;
      }
      return out;
    }

    static parseCreationOptionsFromJSON(optionsJSON) {
      if (!optionsJSON || typeof optionsJSON !== 'object') {
        throw new TypeError('Invalid PublicKeyCredentialCreationOptionsJSON');
      }
      const out = {
        rp: optionsJSON.rp ? Object.assign({}, optionsJSON.rp) : {},
        user: {
          id: base64UrlToArrayBuffer(optionsJSON.user && optionsJSON.user.id),
          name: (optionsJSON.user && optionsJSON.user.name) || '',
          displayName: (optionsJSON.user && optionsJSON.user.displayName) || '',
        },
        challenge: base64UrlToArrayBuffer(optionsJSON.challenge),
        pubKeyCredParams: Array.isArray(optionsJSON.pubKeyCredParams)
          ? optionsJSON.pubKeyCredParams.map((p) => ({ type: p.type || 'public-key', alg: p.alg }))
          : [],
      };
      if (typeof optionsJSON.timeout === 'number') out.timeout = optionsJSON.timeout;
      if (Array.isArray(optionsJSON.excludeCredentials)) {
        out.excludeCredentials = optionsJSON.excludeCredentials.map((desc) => ({
          type: desc.type || 'public-key',
          id: base64UrlToArrayBuffer(desc.id),
          transports: Array.isArray(desc.transports) ? desc.transports.slice() : undefined,
        }));
      }
      if (optionsJSON.authenticatorSelection && typeof optionsJSON.authenticatorSelection === 'object') {
        out.authenticatorSelection = Object.assign({}, optionsJSON.authenticatorSelection);
      }
      if (typeof optionsJSON.attestation === 'string') out.attestation = optionsJSON.attestation;
      if (optionsJSON.extensions && typeof optionsJSON.extensions === 'object') {
        out.extensions = optionsJSON.extensions;
      }
      return out;
    }
  }

  class OrionCredentialsContainer {
    get [Symbol.toStringTag]() { return 'CredentialsContainer'; }
  }

  const defineGlobal = (name, val) => {
    try {
      Object.defineProperty(window, name, {
        value: val,
        configurable: true,
        writable: true,
      });
    } catch (_) {
      window[name] = val;
    }
  };

  if (typeof window.Credential !== 'function') {
    defineGlobal('Credential', OrionCredential);
  }
  if (typeof window.CredentialsContainer !== 'function') {
    defineGlobal('CredentialsContainer', OrionCredentialsContainer);
  }
  defineGlobal('AuthenticatorResponse', OrionAuthenticatorResponse);
  defineGlobal('AuthenticatorAssertionResponse', OrionAuthenticatorAssertionResponse);
  defineGlobal('AuthenticatorAttestationResponse', OrionAuthenticatorAttestationResponse);
  defineGlobal('PublicKeyCredential', OrionPublicKeyCredential);

  const existingContainer = navigator.credentials || null;
  const origGet = existingContainer && typeof existingContainer.get === 'function'
    ? existingContainer.get.bind(existingContainer)
    : null;
  const origCreate = existingContainer && typeof existingContainer.create === 'function'
    ? existingContainer.create.bind(existingContainer)
    : null;
  const origStore = existingContainer && typeof existingContainer.store === 'function'
    ? existingContainer.store.bind(existingContainer)
    : null;
  const origPreventSilentAccess = existingContainer && typeof existingContainer.preventSilentAccess === 'function'
    ? existingContainer.preventSilentAccess.bind(existingContainer)
    : null;

  function makeAbortError(signal) {
    if (signal && signal.reason !== undefined) {
      return signal.reason;
    }
    return new DOMException('The operation was aborted.', 'AbortError');
  }

  function credentialsGet(options) {
    if (!options || typeof options !== 'object' || !options.publicKey) {
      if (origGet) return origGet(options);
      return Promise.reject(new DOMException('Unsupported credential request.', 'NotSupportedError'));
    }

    const signal = options.signal || null;
    if (signal && signal.aborted) {
      return Promise.reject(makeAbortError(signal));
    }

    // Do not pop up a modal prompt for background conditional-mediation autofill requests.
    if (options.mediation === 'conditional') {
      return Promise.reject(
        new DOMException('Conditional mediation is not supported.', 'NotSupportedError')
      );
    }

    const pk = options.publicKey;
    const challengeB64 = bufferSourceToBase64Url(pk.challenge);
    if (!challengeB64) {
      return Promise.reject(new TypeError('publicKey.challenge must be a non-empty BufferSource'));
    }

    let rpId = '';
    if (pk.rpId !== undefined && pk.rpId !== null) {
      if (typeof pk.rpId !== 'string') {
        return Promise.reject(new TypeError('publicKey.rpId must be a string'));
      }
      rpId = pk.rpId;
    }

    const allowCredentials = [];
    if (Array.isArray(pk.allowCredentials)) {
      for (const desc of pk.allowCredentials) {
        if (!desc || typeof desc !== 'object') continue;
        if (desc.type && desc.type !== 'public-key') continue;
        const idB64 = bufferSourceToBase64Url(desc.id);
        if (idB64) allowCredentials.push(idB64);
      }
    }

    return new Promise((resolve, reject) => {
      let settled = false;
      const onAbort = () => {
        if (settled) return;
        settled = true;
        reject(makeAbortError(signal));
      };
      if (signal && typeof signal.addEventListener === 'function') {
        signal.addEventListener('abort', onAbort, { once: true });
      }
      const cleanup = () => {
        if (signal && typeof signal.removeEventListener === 'function') {
          signal.removeEventListener('abort', onAbort);
        }
      };

      const userVerification = typeof pk.userVerification === 'string'
        ? pk.userVerification
        : 'preferred';
      const appidExt = (pk.extensions && typeof pk.extensions.appid === 'string')
        ? pk.extensions.appid
        : '';

      Promise.resolve()
        .then(() => postMessage({
          action: 'get',
          rpId: rpId,
          challenge: challengeB64,
          allowCredentials: allowCredentials,
          userVerification: userVerification,
          appid: appidExt,
        }))
        .then((res) => {
          cleanup();
          if (settled) return;
          settled = true;

          if (!res || res.ok !== true) {
            const errName = (res && typeof res.errorName === 'string' && res.errorName)
              ? res.errorName
              : 'NotAllowedError';
            const errMsg = (res && typeof res.errorMessage === 'string' && res.errorMessage)
              ? res.errorMessage
              : 'The operation either timed out or was not allowed.';
            reject(new DOMException(errMsg, errName));
            return;
          }

          const rawId = base64UrlToArrayBuffer(res.credentialId);
          const clientDataJSON = base64UrlToArrayBuffer(res.clientDataJSON);
          const authenticatorData = base64UrlToArrayBuffer(res.authenticatorData);
          const signature = base64UrlToArrayBuffer(res.signature);
          const userHandle = (typeof res.userHandle === 'string' && res.userHandle.length > 0)
            ? base64UrlToArrayBuffer(res.userHandle)
            : null;

          const assertionResp = new OrionAuthenticatorAssertionResponse(
            clientDataJSON,
            authenticatorData,
            signature,
            userHandle
          );
          const extResults = res.usedAppId === true ? { appid: true } : {};
          const cred = new OrionPublicKeyCredential(
            res.credentialId,
            rawId,
            assertionResp,
            {
              clientDataJSON: res.clientDataJSON,
              authenticatorData: res.authenticatorData,
              signature: res.signature,
              userHandle: res.userHandle || '',
            },
            res.authenticatorAttachment,
            extResults
          );
          resolve(cred);
        })
        .catch(() => {
          cleanup();
          if (settled) return;
          settled = true;
          reject(new DOMException('The operation either timed out or was not allowed.', 'NotAllowedError'));
        });
    });
  }

  function credentialsCreate(options) {
    if (!options || typeof options !== 'object' || !options.publicKey) {
      if (origCreate) return origCreate(options);
      return Promise.reject(new DOMException('Unsupported credential creation request.', 'NotSupportedError'));
    }

    const signal = options.signal || null;
    if (signal && signal.aborted) {
      return Promise.reject(makeAbortError(signal));
    }

    const pk = options.publicKey;
    const challengeB64 = bufferSourceToBase64Url(pk.challenge);
    if (!challengeB64) {
      return Promise.reject(new TypeError('publicKey.challenge must be a non-empty BufferSource'));
    }

    if (!pk.user || typeof pk.user !== 'object') {
      return Promise.reject(new TypeError('publicKey.user is required'));
    }
    const userIdB64 = bufferSourceToBase64Url(pk.user.id);
    if (!userIdB64) {
      return Promise.reject(new TypeError('publicKey.user.id must be a non-empty BufferSource'));
    }

    let rpId = '';
    let rpName = '';
    if (pk.rp && typeof pk.rp === 'object') {
      if (pk.rp.id !== undefined && pk.rp.id !== null) {
        if (typeof pk.rp.id !== 'string') {
          return Promise.reject(new TypeError('publicKey.rp.id must be a string'));
        }
        rpId = pk.rp.id;
      }
      if (typeof pk.rp.name === 'string') {
        rpName = pk.rp.name;
      }
    }

    const userName = typeof pk.user.name === 'string' ? pk.user.name : '';
    const userDisplayName = typeof pk.user.displayName === 'string' ? pk.user.displayName : userName;

    const pubKeyCredParams = [];
    if (Array.isArray(pk.pubKeyCredParams)) {
      for (const param of pk.pubKeyCredParams) {
        if (!param || typeof param !== 'object') continue;
        if (param.type && param.type !== 'public-key') continue;
        if (typeof param.alg === 'number' && Number.isFinite(param.alg)) {
          pubKeyCredParams.push(Math.trunc(param.alg));
        }
      }
    }

    const excludeCredentials = [];
    if (Array.isArray(pk.excludeCredentials)) {
      for (const desc of pk.excludeCredentials) {
        if (!desc || typeof desc !== 'object') continue;
        if (desc.type && desc.type !== 'public-key') continue;
        const idB64 = bufferSourceToBase64Url(desc.id);
        if (idB64) excludeCredentials.push(idB64);
      }
    }

    const sel = (pk.authenticatorSelection && typeof pk.authenticatorSelection === 'object')
      ? pk.authenticatorSelection
      : {};
    let residentKey = 'discouraged';
    if (typeof sel.residentKey === 'string') {
      residentKey = sel.residentKey;
    } else if (sel.requireResidentKey === true) {
      residentKey = 'required';
    }
    const userVerification = typeof sel.userVerification === 'string'
      ? sel.userVerification
      : 'preferred';
    const attestation = typeof pk.attestation === 'string'
      ? pk.attestation
      : 'none';
    const wantCredProps = Boolean(pk.extensions && pk.extensions.credProps === true);

    return new Promise((resolve, reject) => {
      let settled = false;
      const onAbort = () => {
        if (settled) return;
        settled = true;
        reject(makeAbortError(signal));
      };
      if (signal && typeof signal.addEventListener === 'function') {
        signal.addEventListener('abort', onAbort, { once: true });
      }
      const cleanup = () => {
        if (signal && typeof signal.removeEventListener === 'function') {
          signal.removeEventListener('abort', onAbort);
        }
      };

      Promise.resolve()
        .then(() => postMessage({
          action: 'create',
          rpId: rpId,
          rpName: rpName,
          challenge: challengeB64,
          userId: userIdB64,
          userName: userName,
          userDisplayName: userDisplayName,
          pubKeyCredParams: pubKeyCredParams,
          excludeCredentials: excludeCredentials,
          residentKey: residentKey,
          userVerification: userVerification,
          attestation: attestation,
          wantCredProps: wantCredProps,
        }))
        .then((res) => {
          cleanup();
          if (settled) return;
          settled = true;

          if (!res || res.ok !== true) {
            const errName = (res && typeof res.errorName === 'string' && res.errorName)
              ? res.errorName
              : 'NotAllowedError';
            const errMsg = (res && typeof res.errorMessage === 'string' && res.errorMessage)
              ? res.errorMessage
              : 'The operation either timed out or was not allowed.';
            reject(new DOMException(errMsg, errName));
            return;
          }

          const rawId = base64UrlToArrayBuffer(res.credentialId);
          const clientDataJSON = base64UrlToArrayBuffer(res.clientDataJSON);
          const attestationObject = base64UrlToArrayBuffer(res.attestationObject);
          const authenticatorData = base64UrlToArrayBuffer(res.authenticatorData);
          const publicKey = (typeof res.publicKey === 'string' && res.publicKey.length > 0)
            ? base64UrlToArrayBuffer(res.publicKey)
            : null;
          const publicKeyAlgorithm = typeof res.publicKeyAlgorithm === 'number'
            ? res.publicKeyAlgorithm
            : -7;
          const transports = Array.isArray(res.transports) && res.transports.length > 0
            ? res.transports
            : ['usb'];

          const attestationResp = new OrionAuthenticatorAttestationResponse(
            clientDataJSON,
            attestationObject,
            authenticatorData,
            publicKey,
            publicKeyAlgorithm,
            transports
          );
          const extResults = {};
          if (wantCredProps && typeof res.residentKey === 'boolean') {
            extResults.credProps = { rk: res.residentKey };
          }
          const cred = new OrionPublicKeyCredential(
            res.credentialId,
            rawId,
            attestationResp,
            {
              clientDataJSON: res.clientDataJSON,
              attestationObject: res.attestationObject,
              authenticatorData: res.authenticatorData,
              publicKey: res.publicKey || '',
            },
            res.authenticatorAttachment || 'cross-platform',
            extResults
          );
          resolve(cred);
        })
        .catch(() => {
          cleanup();
          if (settled) return;
          settled = true;
          reject(new DOMException('The operation either timed out or was not allowed.', 'NotAllowedError'));
        });
    });
  }

  const credentialsContainer = Object.assign(new OrionCredentialsContainer(), {
    get: credentialsGet,
    create: credentialsCreate,
    store: origStore || (() => Promise.reject(new DOMException('Not supported.', 'NotSupportedError'))),
    preventSilentAccess: origPreventSilentAccess || (() => Promise.resolve()),
  });

  try {
    if (existingContainer) {
      Object.defineProperty(existingContainer, 'get', { value: credentialsGet, configurable: true, writable: true });
      Object.defineProperty(existingContainer, 'create', { value: credentialsCreate, configurable: true, writable: true });
    } else {
      Object.defineProperty(navigator, 'credentials', {
        value: credentialsContainer,
        configurable: true,
        enumerable: true,
      });
    }
  } catch (_) {
    try {
      Object.defineProperty(Navigator.prototype, 'credentials', {
        get() { return credentialsContainer; },
        configurable: true,
      });
    } catch (__) {
      // ignore if host environment locks Navigator.prototype
    }
  }
})();
)JS";
}

} // namespace orion::gtk

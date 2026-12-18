"""Issue per-session TURN credentials without exposing the deployment secret."""
import base64
import hashlib
import hmac
import time


TTL_SECONDS = 86400
SECRET_KEYS = ('GEOCLOUD_TURN_SHARED_SECRET',)


def browser_ice_servers(entries):
    result = []
    for entry in entries:
        urls = entry['urls']
        if isinstance(urls, str):
            urls = [urls]
        stun = [url for url in urls if isinstance(url, str) and url.lower().startswith(('stun:', 'stuns:'))]
        turn = [url for url in urls if isinstance(url, str) and url.lower().startswith(('turn:', 'turns:'))]
        if stun:
            result.append({'urls': stun})
        if turn:
            username, password = entry['username'], entry['credential']
            if not isinstance(username, str) or not username or not isinstance(password, str) or not password:
                raise ValueError('Missing TURN credentials')
            result.append({'urls': turn, 'username': username, 'credential': password})
    if not any('credential' in entry for entry in result):
        raise ValueError('No TURN server configured')
    return result


class TurnCredentials:
    def __init__(self, env):
        self.secret = env.get('GEOCLOUD_TURN_SHARED_SECRET', '')
        self.urls = [url.strip() for url in env.get('GEOCLOUD_TURN_URLS', '').split(',') if url.strip()]
        configured = bool(self.secret or self.urls)
        if configured and (not self.secret or not any(url.lower().startswith(('turn:', 'turns:'))
                                                      for url in self.urls)):
            raise ValueError('Set both GEOCLOUD_TURN_URLS and GEOCLOUD_TURN_SHARED_SECRET')
        self.enabled = configured

    def issue(self, session_id):
        expires = int(time.time()) + TTL_SECONDS
        username = f'{expires}:{session_id}'
        digest = hmac.new(self.secret.encode('utf-8'), username.encode('utf-8'), hashlib.sha1).digest()
        entries = [{'urls': self.urls, 'username': username,
                    'credential': base64.b64encode(digest).decode('ascii')}]
        return {'iceServers': browser_ice_servers(entries), 'expiresAt': expires}

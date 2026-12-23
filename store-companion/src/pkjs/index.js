var REPACKER_URL = 'https://junderscoreb.github.io/below-the-root-pebble/';

var LAUNCHER_HTML = require('./launcher_html.js');

function getReturnTo() {
  var isEmulator = (typeof Pebble === 'undefined') || Pebble.platform === 'pypkjs';
  return isEmulator ? '$$$RETURN_TO$$$' : 'pebblejs://close#';
}

function sendStatusToWatch(status, sizeKb) {
  try {
    Pebble.sendAppMessage(
      {
        RepackStatus: status ? 1 : 0,
        RepackSizeKb: sizeKb || 0
      },
      function() {
        console.log('Below the Root Repacker status synced: ' + status);
      },
      function(err) {
        console.log('Failed to sync status: ' + JSON.stringify(err));
      }
    );
  } catch (e) {
    console.log('sendAppMessage exception: ' + e);
  }
}

Pebble.addEventListener('ready', function() {
  var savedStatus = parseInt(localStorage.getItem('btr_repack_status') || '0', 10);
  var savedKb = parseInt(localStorage.getItem('btr_repack_size_kb') || '0', 10);
  if (savedStatus === 1) {
    sendStatusToWatch(1, savedKb);
  }
});

Pebble.addEventListener('showConfiguration', function() {
  var html = LAUNCHER_HTML
    .replace(/__REPACKER_URL__/g, REPACKER_URL)
    .replace(/__RETURN_TO__/g, getReturnTo());
  var url = 'data:text/html;charset=utf-8,' + encodeURIComponent(html);
  console.log('Opening Below the Root Repacker Settings (' + url.length + ' chars)');
  Pebble.openURL(url);
});

Pebble.addEventListener('webviewclosed', function(e) {
  if (!e || !e.response) return;
  try {
    var data = JSON.parse(decodeURIComponent(e.response));
    var status = data && data.status ? 1 : 0;
    var sizeKb = (data && data.size) ? Math.round(data.size / 1024) : 0;
    localStorage.setItem('btr_repack_status', String(status));
    localStorage.setItem('btr_repack_size_kb', String(sizeKb));
    sendStatusToWatch(status, sizeKb);
  } catch (err) {
    console.log('Could not parse webviewclosed response: ' + err);
  }
});

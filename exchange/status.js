'use strict';
const el = id => document.getElementById(id);
const states = {reserved:'待上传',uploading:'上传中',queued:'等待收取',delivered:'已送达',rejected:'包校验失败'};
let token = '', timer, generation = 0;

function bytes(value) {
  const units = ['B', 'KiB', 'MiB', 'GiB', 'TiB'];
  let unit = 0;
  while (unit < units.length - 1 && value >= 1024) { value /= 1024; unit++; }
  return value.toLocaleString('zh-CN', {maximumFractionDigits: 1}) + ' ' + units[unit];
}
function node(tag, text) {
  const item = document.createElement(tag);
  item.textContent = text;
  return item;
}
function render(data) {
  ['queued','uploading','delivered'].forEach(key => el(key).textContent = data.states[key]?.count || 0);
  el('storage').textContent = bytes(data.used_bytes) + ' / ' + bytes(data.quota_bytes);
  el('usage').textContent = '原包 ' + bytes(data.stored_bytes) + ' · 上传预留 ' + bytes(data.reserved_bytes);
  el('time').textContent = new Date().toLocaleTimeString('zh-CN') + ' 更新';
  el('reviews').replaceChildren(...data.reviews.map(review => {
    const row = document.createElement('tr');
    let status = states[review.status] || review.status;
    if (['delivered', 'queued'].includes(review.status) && !review.has_blob) status += '（原包缺失）';
    const submitted = new Date(review.submitted_at * 1000).toLocaleString('zh-CN');
    for (const value of [review.title,review.display_name ? review.display_name + ' · ' + review.target_ip : review.target_ip,submitted,bytes(review.size_bytes),status]) {
      row.append(node('td', value));
    }
    row.lastChild.className = review.status === 'rejected' ? 'state warn' : 'state';
    return row;
  }));
  el('receivers').replaceChildren(...data.receivers.map(peer => {
    const item = node('li', (peer.display_name || '未命名接收端') + ' · ' + peer.ip);
    item.append(node('small',(peer.online ? '在线' : '离线') + ' · 最近连接 ' + new Date(peer.seen * 1000).toLocaleString('zh-CN')));
    return item;
  }));
  el('no-reviews').hidden = !!data.reviews.length;
  el('no-receivers').hidden = !!data.receivers.length;
}
function logout() {
  generation++;
  token = '';
  clearTimeout(timer);
  el('dashboard').hidden = el('logout').hidden = true;
  el('login').hidden = false;
  el('message').textContent = '';
  el('reviews').replaceChildren();
  el('receivers').replaceChildren();
  el('token').focus();
}
async function refresh(version) {
  try {
    const response = await fetch('/v1/status', {cache:'no-store', headers:{Authorization:'Bearer ' + token}});
    if (version !== generation) return;
    if (response.status === 401) { logout(); el('message').textContent = '令牌无效，请重新输入。'; return; }
    if (!response.ok) throw new Error();
    const data = await response.json();
    if (version !== generation) return;
    render(data);
    el('message').textContent = '';
    el('dashboard').hidden = el('logout').hidden = false;
    el('login').hidden = true;
  } catch {
    if (version === generation) el('message').textContent = '暂时无法获取状态，稍后自动重试。';
  }
  if (version === generation) timer = setTimeout(() => refresh(version), 4000);
}
el('logout').addEventListener('click', logout);
el('login').addEventListener('submit', event => {
  event.preventDefault();
  clearTimeout(timer);
  token = el('token').value;
  el('token').value = '';
  refresh(++generation);
});

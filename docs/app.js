'use strict';

// The page has no server. The bot puts the data into the link after "#d=", and the changes go
// back through Telegram as one message, after which Telegram closes the page.
// Days are counted from 1970-01-01 in Moscow (UTC+3, no daylight saving time).

const KINDS = ['Домашка', 'Контрольная', 'Экзамен'];
const WEEKDAYS = ['пн', 'вт', 'ср', 'чт', 'пт', 'сб', 'вс'];
const MONTHS = ['Январь', 'Февраль', 'Март', 'Апрель', 'Май', 'Июнь', 'Июль', 'Август', 'Сентябрь',
  'Октябрь', 'Ноябрь', 'Декабрь'];
const MONTHS_OF = ['января', 'февраля', 'марта', 'апреля', 'мая', 'июня', 'июля', 'августа',
  'сентября', 'октября', 'ноября', 'декабря'];
// Minutes before the due time. An item without time is due at the end of the day.
const PINGS = {
  time: [[1440, 'за день'], [180, 'за 3 часа'], [60, 'за час']],
  day: [[1680, 'накануне в 20:00'], [360, 'в тот же день в 18:00']],
};
const MAX_MESSAGE = 4096; // bytes, the limit of Telegram
const MONTHS_AHEAD = 12;
// "pause" of the digest: on, off without an end, or the day when it comes back.
const ON = -1;
const OFF = 0;
const LATEST_DIGEST = 22 * 60;

const $ = (id) => document.getElementById(id);

// ---------------------------------------------------------------- Telegram

const telegram = {
  available: () => Boolean(window.TelegramWebviewProxy || (window.external && 'notify' in window.external) ||
    window.parent !== window),
  post(type, data = {}) {
    if (window.TelegramWebviewProxy) {
      window.TelegramWebviewProxy.postEvent(type, JSON.stringify(data));
    } else if (window.external && 'notify' in window.external) {
      window.external.notify(JSON.stringify({ eventType: type, eventData: data }));
    } else if (window.parent !== window) {
      window.parent.postMessage(JSON.stringify({ eventType: type, eventData: data }), '*');
    }
  },
};

function applyTheme(theme) {
  const root = document.documentElement;
  const color = (name) => (/^#[0-9a-f]{6}$/i.test(theme[name] || '') ? theme[name] : null);
  const page = color('secondary_bg_color');
  const card = color('section_bg_color') || color('bg_color');
  const base = card || page;
  const dark = base
    ? [1, 3, 5].reduce((sum, i) => sum + parseInt(base.slice(i, i + 2), 16), 0) < 384
    : matchMedia('(prefers-color-scheme: dark)').matches;
  root.classList.toggle('dark', dark);
  const set = (variable, value) => (value ? root.style.setProperty(variable, value)
    : root.style.removeProperty(variable));
  // Some themes use one colour for both, then the cards would be invisible.
  set('--page', page && page !== card ? page : null);
  set('--card', page && page !== card ? card : null);
  set('--text', color('text_color'));
  set('--hint', color('hint_color'));
  set('--accent', color('button_color'));
  set('--on-accent', color('button_text_color'));
}

function onTelegramEvent(type, data) {
  if (type === 'theme_changed' && data && data.theme_params) applyTheme(data.theme_params);
}

// ---------------------------------------------------------------- data

// Telegram adds its own parameters to the same part of the link.
function parameter(name) {
  const match = location.hash.match(new RegExp(`[#&?]${name}=([^&]*)`));
  return match ? match[1] : '';
}

function parseJson(text, decode = (value) => value) {
  try { return JSON.parse(decode(text)); } catch { return null; }
}

function readData() {
  try {
    const bytes = atob(parameter('d').replace(/-/g, '+').replace(/_/g, '/'));
    const data = JSON.parse(new TextDecoder().decode(Uint8Array.from(bytes, (c) => c.charCodeAt(0))));
    return data.v === 1 ? data : null;
  } catch {
    return null;
  }
}

const now = () => Math.floor(Date.now() / 60000) + 180; // minutes, Moscow
const today = () => Math.floor(now() / 1440);
const isLate = (item) => (item.day + (item.minute < 0 ? 1 : 0)) * 1440 + Math.max(item.minute, 0) <= now();

const date = (day) => new Date(day * 86400000);
const isoDate = (day) => date(day).toISOString().slice(0, 10);
const dayFromIso = (iso) => Math.round(Date.parse(`${iso}T00:00:00Z`) / 86400000);
const weekday = (day) => (day + 3) % 7;
const monthOf = (day) => date(day).getUTCFullYear() * 12 + date(day).getUTCMonth();
const firstDay = (month) => Date.UTC(Math.floor(month / 12), month % 12, 1) / 86400000;
const longDay = (day) => `${WEEKDAYS[weekday(day)]}, ${date(day).getUTCDate()} ${MONTHS_OF[date(day).getUTCMonth()]}`;
const clock = (minute) => `${String(Math.floor(minute / 60)).padStart(2, '0')}:${String(minute % 60).padStart(2, '0')}`;

const state = {
  people: [],     // names of the others; the user is bit 0 of "who", they are bits 1, 2...
  subjects: [],
  items: [],      // with "status": '', 'new', 'changed', 'done', 'deleted'
  month: 0,
  chosen: null,   // day
  form: null,     // the item being edited, or a new one
  digest: null,   // { minute, pause }, as saved in the bot; null if the bot is too old
  newDigest: null,   // the same, changed here but not sent yet
  digestForm: null,  // the same, while its screen is open
};

const visible = () => state.items.filter((item) => item.kind === 0 || !isLate(item));

function changes() {
  const pack = (item) => ({
    ...(item.id ? { id: item.id } : {}),
    k: item.kind, s: item.subject, n: item.title, d: item.day, m: item.minute, w: item.who, p: item.pings,
  });
  const having = (status) => state.items.filter((item) => item.status === status);
  const result = { v: 1 };
  const put = (key, list) => { if (list.length) result[key] = list; };
  put('add', having('new').map(pack));
  put('edit', state.items.filter((item) => item.edited && item.status !== 'deleted').map(pack));
  put('done', having('done').map((item) => item.id));
  put('del', having('deleted').map((item) => item.id));
  if (state.newDigest) result.g = { t: state.newDigest.minute, p: state.newDigest.pause };
  return result;
}

const countChanges = () => state.items.filter((item) => item.status).length + (state.newDigest ? 1 : 0);
const messageSize = () => new TextEncoder().encode(JSON.stringify(changes())).length;

// ---------------------------------------------------------------- drawing

function make(tag, properties = {}, ...children) {
  const { data, ...rest } = properties;
  const element = Object.assign(document.createElement(tag), rest);
  for (const [name, value] of Object.entries(data || {})) element.setAttribute(name, value);
  element.append(...children.filter((child) => child !== null));
  return element;
}

function drawCalendar() {
  const first = firstDay(state.month);
  const end = firstDay(state.month + 1);
  const current = monthOf(today());
  $('month-title').textContent = `${MONTHS[state.month % 12]} ${Math.floor(state.month / 12)}`;
  $('prev').disabled = state.month <= current && !visible().some((item) => item.day < first);
  $('next').disabled = state.month >= current + MONTHS_AHEAD;

  const cells = [];
  for (let i = 0; i < weekday(first); i += 1) cells.push(make('span'));
  for (let day = first; day < end; day += 1) {
    const items = visible().filter((item) => item.day === day && item.status !== 'deleted');
    const kinds = [...new Set(items.map((item) => item.kind))].sort();
    const classes = ['day'];
    if (day < today()) classes.push('past');
    if (day === today()) classes.push('today');
    if (day === state.chosen) classes.push('chosen');
    cells.push(make('button', {
      type: 'button',
      className: classes.join(' '),
      onclick: () => { state.chosen = state.chosen === day ? null : day; draw(); },
      data: { 'aria-label': `${longDay(day)}, дедлайнов: ${items.length}`, 'aria-pressed': day === state.chosen },
    }, String(date(day).getUTCDate()),
    make('span', { className: 'dots' }, ...kinds.map((kind) => make('i', { className: `dot kind-${kind}` })))));
  }
  $('days').replaceChildren(...cells);
}

function describe(item, withDay) {
  const when = [withDay ? longDay(item.day) : '', item.minute < 0 ? '' : clock(item.minute)];
  const parts = [item.kind ? KINDS[item.kind].toLowerCase() : '', item.title,
    when.filter(Boolean).join(', ')];
  if (state.people.length && item.who !== 1) {
    parts.push(item.who & 1 ? 'общий' : `для: ${whoNames(item.who)}`);
  }
  return parts.filter(Boolean).join(' · ');
}

const personName = (index) => state.people[index] || 'друг';
const whoNames = (who) => state.people.map((_, i) => (who >> (i + 1) & 1 ? personName(i) : '')).filter(Boolean).join(', ');

function drawItem(item, withDay) {
  const tags = { new: 'новое', changed: 'изменено', done: 'готово', deleted: 'удалено' };
  const gone = item.status === 'done' || item.status === 'deleted';
  const mine = item.who & 1;
  const checkbox = mine && item.id && item.status !== 'deleted' ? make('button', {
    type: 'button',
    className: 'check',
    onclick: () => {
      item.status = item.status === 'done' ? (item.edited ? 'changed' : '') : 'done';
      draw();
    },
    data: { role: 'checkbox', 'aria-checked': item.status === 'done', 'aria-label': `Готово: ${item.subject}` },
  }, make('i')) : null;
  return make('div', { className: gone ? 'item gone' : 'item' }, checkbox, make('button', {
    type: 'button',
    className: 'open',
    onclick: () => {
      if (item.status === 'deleted') { item.status = item.edited ? 'changed' : ''; draw(); } else openForm(item);
    },
  }, make('i', { className: `dot kind-${item.kind}` }), make('b', {}, item.subject),
  item.status ? make('span', { className: 'tag' }, `  ${tags[item.status]}`) : null,
  make('small', {}, item.status === 'deleted' ? 'нажми, чтобы вернуть' : describe(item, withDay))));
}

function drawList() {
  const items = visible().sort((a, b) => a.day - b.day
    || (a.minute < 0 ? 1440 : a.minute) - (b.minute < 0 ? 1440 : b.minute));
  const groups = [];
  const group = (title, list, withDay, late = false) => {
    if (!list.length) return;
    groups.push(make('h2', { className: late ? 'group late' : 'group' }, title),
      make('div', { className: 'card items' }, ...list.map((item) => drawItem(item, withDay))));
  };
  if (state.chosen !== null) {
    group(longDay(state.chosen), items.filter((item) => item.day === state.chosen), false);
    if (!groups.length) groups.push(make('p', { className: 'empty' }, `${longDay(state.chosen)}: дедлайнов нет`));
  } else {
    const onTime = items.filter((item) => !isLate(item));
    group('Просрочено', items.filter(isLate), true, true);
    group('Сегодня', onTime.filter((item) => item.day === today()), false);
    group('Завтра', onTime.filter((item) => item.day === today() + 1), false);
    group('Дальше', onTime.filter((item) => item.day > today() + 1), true);
    if (!groups.length) groups.push(make('p', { className: 'empty' }, 'Дедлайнов нет'));
  }
  $('list').replaceChildren(...groups);
}

function draw() {
  drawCalendar();
  drawList();
  const count = countChanges();
  const editing = state.form !== null || state.digestForm !== null;
  $('bar').hidden = count === 0 || editing;
  $('save').textContent = `Сохранить изменения: ${count}`;
  $('home').hidden = editing;
  $('form').hidden = state.form === null;
  $('digest').hidden = state.digestForm === null;
  $('open-digest').hidden = state.digest === null;
  $('open-digest').classList.toggle('changed', state.newDigest !== null);
  telegram.post('web_app_setup_closing_behavior', { need_confirmation: count > 0 || editing });
}

// ---------------------------------------------------------------- form

function choices(container, options, isOn, choose, attribute) {
  container.replaceChildren(...options.map(([value, text]) => make('button', {
    type: 'button',
    onclick: () => choose(value),
    data: attribute === 'aria-checked' ? { role: 'radio', 'aria-checked': isOn(value) } : { 'aria-pressed': isOn(value) },
  }, text)));
}

function pingChoices(form) {
  const end = form.minute < 0 ? (form.day + 1) * 1440 : form.day * 1440 + form.minute;
  return PINGS[form.minute < 0 ? 'day' : 'time'].filter(([before]) => end - before > now());
}

function drawForm() {
  const { form } = state;
  $('form-title').textContent = form.source ? 'Изменить дедлайн' : 'Новый дедлайн';
  $('title-label').textContent = form.kind ? 'Темы, если нужно' : 'Что сделать';
  $('title').placeholder = form.kind ? 'интегралы' : 'дз 7';
  $('time-note').textContent = form.minute < 0 ? 'Без времени: срок до конца дня.' : '';
  $('apply').textContent = form.source ? 'Готово' : 'Добавить';
  $('remove').hidden = !form.source;

  choices($('kind'), KINDS.map((name, kind) => [kind, name]), (kind) => kind === form.kind,
    (kind) => { form.kind = kind; drawForm(); }, 'aria-checked');
  choices($('subjects'), state.subjects.slice(0, 8).map((name) => [name, name]), (name) => name === form.subject,
    (name) => { form.subject = name; $('subject').value = name; drawForm(); }, 'aria-pressed');

  const everybody = 2 ** (state.people.length + 1) - 1;
  $('who-block').hidden = state.people.length === 0;
  choices($('who'), [[1, 'Мне'], ...state.people.map((_, i) => [2 ** (i + 1), state.people[i] || 'Другу']),
    [everybody, state.people.length === 1 ? 'Обоим' : 'Всем']], (who) => who === form.who,
  (who) => { form.who = who; drawForm(); }, 'aria-checked');

  const pings = Number.isInteger(form.day) ? pingChoices(form) : [];
  $('pings-block').hidden = !(form.who & 1) || pings.length === 0;
  choices($('pings'), pings, (before) => form.pings.includes(before), (before) => {
    form.pings = form.pings.includes(before) ? form.pings.filter((p) => p !== before) : [...form.pings, before];
    drawForm();
  }, 'aria-pressed');
}

function openForm(item) {
  state.form = item
    ? { ...item, pings: [...item.pings], source: item }
    : {
      id: 0, kind: 0, subject: '', title: '', minute: -1, who: 1, pings: [],
      day: Math.max(state.chosen ?? today() + 1, today()), edited: false, source: null,
    };
  $('subject').value = state.form.subject;
  $('title').value = state.form.title;
  $('date').value = isoDate(state.form.day);
  $('date').min = isoDate(Math.min(state.form.day, today()));
  $('date').max = isoDate(firstDay(monthOf(today()) + MONTHS_AHEAD + 1) - 1);
  $('time').value = state.form.minute < 0 ? '' : clock(state.form.minute);
  $('error').textContent = '';
  drawForm();
  draw();
  scrollTo(0, 0);
}

function closeForm() {
  state.form = null;
  draw();
  scrollTo(0, 0);
}

// Returns what is wrong, or ''.
function check(form) {
  if (!form.subject) return 'Напиши предмет.';
  if (!Number.isInteger(form.day)) return 'Выбери дату.';
  const same = form.source && form.source.day === form.day && form.source.minute === form.minute;
  if (!same && isLate(form)) return 'Этот срок уже прошёл.';
  return '';
}

function applyForm() {
  const { form } = state;
  form.subject = $('subject').value.trim().replace(/\s+/g, ' ');
  form.title = $('title').value.trim().replace(/\s+/g, ' ');
  const problem = check(form);
  $('error').textContent = problem;
  if (problem) return;

  const allowed = form.who & 1 ? pingChoices(form).map(([before]) => before) : [];
  form.pings = form.pings.filter((before) => allowed.includes(before));
  const { source, ...values } = form;
  const target = source || {};
  const previous = { ...target };
  const differs = ['kind', 'subject', 'title', 'day', 'minute', 'who'].some((key) => target[key] !== values[key])
    || [...values.pings].sort().join() !== [...(target.pings || [])].sort().join();
  if (source && !differs) { closeForm(); return; }

  Object.assign(target, values, source && source.id
    ? { edited: true, status: source.status === 'done' ? 'done' : 'changed' } : { status: 'new' });
  if (!source) state.items.push(target);
  if (messageSize() > MAX_MESSAGE) {
    if (source) Object.assign(source, previous); else state.items.pop();
    $('error').textContent = 'Слишком много изменений за один раз. Вернись назад и сначала сохрани их.';
    return;
  }
  if (!state.subjects.includes(target.subject)) state.subjects.unshift(target.subject);
  state.month = monthOf(target.day);
  if (state.chosen !== null) state.chosen = target.day;
  closeForm();
}

function removeItem() {
  const { source } = state.form;
  if (source.id) source.status = 'deleted'; else state.items.splice(state.items.indexOf(source), 1);
  closeForm();
}

function readTime() {
  const [hours, minutes] = $('time').value.split(':').map(Number);
  const { form } = state;
  const hadTime = form.minute >= 0;
  form.minute = $('time').value ? hours * 60 + minutes : -1;
  if (hadTime !== form.minute >= 0) {
    // The closest reminders of the other kind, as the bot does.
    form.pings = [...new Set(form.pings.map((before) => (form.minute < 0
      ? (before >= 1440 ? 1680 : 360) : (before === 1680 ? 1440 : 180))))];
  }
  drawForm();
}

// ---------------------------------------------------------------- digest settings

function drawDigest() {
  const { minute, pause } = state.digestForm;
  const setPause = (value) => {
    state.digestForm.pause = value;
    $('digest-day').value = value > 0 ? isoDate(value) : '';
    drawDigest();
  };
  choices($('digest-on'), [[true, 'Включена'], [false, 'Выключена']], (on) => on === (pause === ON),
    (on) => { if (on !== (pause === ON)) setPause(on ? ON : today() + 7); }, 'aria-checked');
  $('digest-off-block').hidden = pause === ON;
  choices($('digest-for'), [[3, '3 дня'], [7, 'Неделя'], [14, '2 недели'], [30, 'Месяц'], [OFF, 'Пока не включу']],
    (days) => pause === (days === OFF ? OFF : today() + days),
    (days) => setPause(days === OFF ? OFF : today() + days), 'aria-pressed');

  const time = minute === null ? '' : ` в ${clock(minute)}`;
  let note = `Каждый день${time} по Москве.`;
  if (pause === OFF) note = 'Раз в 2 недели бот напомнит, что сводка выключена.';
  if (pause > 0) note = `Снова придёт: ${longDay(pause)}${time}.`;
  if (pause === null) note = 'Выбери срок или дату.';
  $('digest-note').textContent = pause === ON || pause === null ? note : `${note} Отдельные напоминания о дедлайнах приходят как обычно.`;
}

function openDigest() {
  state.digestForm = { ...(state.newDigest || state.digest) };
  const { minute, pause } = state.digestForm;
  $('digest-time').value = clock(minute);
  $('digest-day').value = pause > 0 ? isoDate(pause) : '';
  $('digest-day').min = isoDate(today() + 1);
  $('digest-day').max = isoDate(today() + 366);
  $('digest-error').textContent = '';
  drawDigest();
  draw();
  scrollTo(0, 0);
}

function closeDigest() {
  state.digestForm = null;
  draw();
  scrollTo(0, 0);
}

function applyDigest() {
  const { minute, pause } = state.digestForm;
  let problem = '';
  if (minute === null) problem = 'Выбери время.';
  else if (minute >= LATEST_DIGEST) problem = 'Сводка может приходить не позже 21:59.';
  else if (pause === null) problem = 'Выбери срок или дату.';
  else if (pause > 0 && pause <= today()) problem = 'Выбери день не раньше завтрашнего.';
  $('digest-error').textContent = problem;
  if (problem) return;
  const same = minute === state.digest.minute && pause === state.digest.pause;
  state.newDigest = same ? null : { minute, pause };
  closeDigest();
}

// ---------------------------------------------------------------- start

function send() {
  telegram.post('web_app_setup_closing_behavior', { need_confirmation: false });
  telegram.post('web_app_data_send', { data: JSON.stringify(changes()) });
  $('save').disabled = true;
  setTimeout(() => {
    $('save').disabled = false;
    $('as-of').textContent = 'Окно не закрылось? Открой календарь кнопкой под полем ввода и попробуй ещё раз.';
  }, 3000);
}

function showMessage(text) {
  $('message').textContent = text;
  $('message').hidden = false;
}

function start() {
  window.Telegram = { WebView: { receiveEvent: onTelegramEvent } };
  window.TelegramGameProxy_receiveEvent = onTelegramEvent;
  window.TelegramGameProxy = { receiveEvent: onTelegramEvent };
  window.addEventListener('message', (event) => {
    if (event.source !== window.parent || typeof event.data !== 'string') return;
    const message = parseJson(event.data);
    if (message) onTelegramEvent(message.eventType, message.eventData);
  });

  applyTheme(parseJson(parameter('tgWebAppThemeParams'), decodeURIComponent) || {});
  telegram.post('web_app_set_header_color', { color_key: 'secondary_bg_color' });
  telegram.post('web_app_set_background_color', { color: getComputedStyle(document.documentElement)
    .getPropertyValue('--page').trim() });
  telegram.post('web_app_setup_swipe_behavior', { allow_vertical_swipe: false });
  telegram.post('web_app_expand');
  telegram.post('web_app_ready');

  const data = readData();
  if (!data || !telegram.available()) {
    showMessage('Открой календарь в чате с ботом: кнопка «Календарь» под полем ввода. Если её нет, напиши боту /start.');
    return;
  }
  state.people = data.u;
  state.subjects = data.s;
  state.items = data.i.map(([id, kind, subject, title, day, minute, who, pings]) => ({
    id, kind, subject, title, day, minute, who, pings, status: '', edited: false,
  }));
  // A pause that has ended is over even if the button is older than that.
  if (data.g) state.digest = { minute: data.g.t, pause: data.g.p > 0 && data.g.p <= today() ? ON : data.g.p };
  state.month = monthOf(today());
  const made = data.t / 60 + 180;
  $('as-of').textContent = `Данные на ${longDay(Math.floor(made / 1440))}, ${clock(Math.floor(made) % 1440)}.`
    + (data.m ? ` Ещё ${data.m} не поместились, они есть в /list.` : '');

  $('prev').onclick = () => { state.month -= 1; draw(); };
  $('next').onclick = () => { state.month += 1; draw(); };
  $('add').onclick = () => openForm(null);
  $('save').onclick = send;
  $('open-digest').onclick = openDigest;
  $('digest-back').onclick = closeDigest;
  $('digest').onsubmit = (event) => { event.preventDefault(); applyDigest(); };
  $('digest-time').oninput = () => {
    const [hours, minutes] = $('digest-time').value.split(':').map(Number);
    state.digestForm.minute = $('digest-time').value ? hours * 60 + minutes : null;
    drawDigest();
  };
  $('digest-day').oninput = () => {
    state.digestForm.pause = $('digest-day').value ? dayFromIso($('digest-day').value) : null;
    drawDigest();
  };
  $('back').onclick = closeForm;
  $('remove').onclick = removeItem;
  $('form').onsubmit = (event) => { event.preventDefault(); applyForm(); };
  $('subject').oninput = () => { state.form.subject = $('subject').value.trim(); drawForm(); };
  $('subject').onkeydown = (event) => {
    if (event.key === 'Enter') { event.preventDefault(); $('title').focus(); }
  };
  $('date').oninput = () => { state.form.day = $('date').value ? dayFromIso($('date').value) : null; drawForm(); };
  $('time').oninput = readTime;
  draw();
}

start();

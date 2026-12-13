/*
 * pages.js - Cac man hinh bo sung (Cong Minh):
 *   #/practice         Luyen tap
 *   #/profile          Ho so ca nhan & doi mat khau
 *   #/admin/questions  Quan tri ngan hang cau hoi & phan loai (ADMIN)
 *   #/admin/logs       Nhat ky hoat dong (ADMIN)
 *
 * Moi man hinh la mot ham nhan ctx (cac tien ich chung do app.js cung cap):
 *   ctx = { app, state, esc, toast, confirmBox, go, handleError, isAdmin }
 * app.js goi AppPages[route](ctx, parts) khi dieu huong.
 */
var AppPages = (function () {
  var DIFF = { EASY: 'Dễ', MEDIUM: 'Trung bình', HARD: 'Khó' };
  var LEVELS = ['SUBJECT', 'CHAPTER', 'LESSON', 'TOPIC'];
  var LEVEL_TEXT = { SUBJECT: 'Môn học', CHAPTER: 'Chương', LESSON: 'Bài', TOPIC: 'Chủ đề' };
  var LEVEL_ID = { SUBJECT: 'subject_id', CHAPTER: 'chapter_id', LESSON: 'lesson_id', TOPIC: 'topic_id' };
  var LIST_KEY = { SUBJECT: 'subjects', CHAPTER: 'chapters', LESSON: 'lessons', TOPIC: 'topics' };
  var CHILD_COUNT = { SUBJECT: 'chapter_count', CHAPTER: 'lesson_count', LESSON: 'topic_count', TOPIC: 'question_count' };

  // Thong bao loi tieng Viet cho cac ma loi thuong gap (server tra message khong dau)
  var ERROR_TEXT = {
    IN_USE: 'Mục này vẫn còn dữ liệu bên trong (mục con hoặc câu hỏi), hãy xoá hoặc chuyển chúng trước.',
    NOT_ENOUGH_QUESTIONS: 'Ngân hàng không đủ câu hỏi theo bộ lọc. Hãy giảm số câu hoặc bỏ bớt điều kiện lọc.',
    FORBIDDEN: 'Bạn không có quyền thực hiện thao tác này.',
    NOT_FOUND: 'Không tìm thấy dữ liệu (có thể đã bị xoá).',
    INVALID_PAYLOAD: 'Dữ liệu nhập không hợp lệ.',
    DUPLICATE: 'Dữ liệu bị trùng (ví dụ mã môn đã tồn tại).'
  };
  function errMsg(err) { return ERROR_TEXT[err.code] || err.message || 'Có lỗi xảy ra'; }

  /* ---------- Tien ich chung ---------- */

  // Thoi gian tu SQLite: "YYYY-MM-DD HH:MM:SS" (UTC) hoac ISO 8601
  function fmtDb(s) {
    if (!s) return '—';
    var iso = /^\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}$/.test(s) ? s.replace(' ', 'T') + 'Z' : s;
    var d = new Date(iso);
    if (isNaN(d)) return s;
    return d.toLocaleString('vi-VN', { hour: '2-digit', minute: '2-digit', second: '2-digit', day: '2-digit', month: '2-digit', year: 'numeric' });
  }

  function diffBadge(esc, d) {
    return '<span class="badge diff-' + esc(d) + '">' + esc(DIFF[d] || d) + '</span>';
  }

  /*
   * Hop thoai nhap lieu dung chung.
   * fields: [{ name, label, type: 'text'|'number'|'textarea'|'select'|'password', value, options: [[value, text]], required, min, max, hint }]
   * onSubmit(values) tra ve Promise; loi se hien trong hop thoai, thanh cong thi dong.
   */
  function formModal(ctx, title, fields, onSubmit, okText) {
    var esc = ctx.esc;
    var bg = document.createElement('div');
    bg.className = 'modal-bg';
    bg.innerHTML =
      '<form class="card modal form" novalidate>' +
      '<h3>' + esc(title) + '</h3>' +
      fields.map(function (f) {
        var v = f.value == null ? '' : f.value;
        var attrs = ' name="' + esc(f.name) + '"' + (f.required ? ' required' : '') +
          (f.min != null ? ' min="' + f.min + '"' : '') + (f.max != null ? ' max="' + f.max + '"' : '');
        var input;
        if (f.type === 'textarea') input = '<textarea rows="3"' + attrs + '>' + esc(v) + '</textarea>';
        else if (f.type === 'select') {
          input = '<select' + attrs + '>' + f.options.map(function (o) {
            return '<option value="' + esc(o[0]) + '"' + (String(o[0]) === String(v) ? ' selected' : '') + '>' + esc(o[1]) + '</option>';
          }).join('') + '</select>';
        } else input = '<input type="' + (f.type || 'text') + '"' + attrs + ' value="' + esc(v) + '">';
        return '<label>' + esc(f.label) + input + (f.hint ? '<span class="hint">' + esc(f.hint) + '</span>' : '') + '</label>';
      }).join('') +
      '<div class="form-error"></div>' +
      '<div class="row" style="justify-content:flex-end">' +
      '<button type="button" class="btn btn-ghost" data-act="cancel">Huỷ</button>' +
      '<button type="submit" class="btn">' + esc(okText || 'Lưu') + '</button></div></form>';
    var form = bg.querySelector('form');
    var errEl = bg.querySelector('.form-error');
    function close() { bg.remove(); }
    bg.addEventListener('click', function (e) {
      if (e.target === bg || e.target.getAttribute('data-act') === 'cancel') close();
    });
    form.addEventListener('submit', function (e) {
      e.preventDefault();
      var values = {};
      for (var i = 0; i < fields.length; i++) {
        var f = fields[i];
        var raw = form.elements[f.name].value.trim();
        if (f.required && raw === '') { errEl.textContent = 'Vui lòng nhập "' + f.label + '"'; return; }
        values[f.name] = f.type === 'number' ? (raw === '' ? null : Number(raw)) : raw;
      }
      var btn = form.querySelector('[type=submit]');
      btn.disabled = true;
      Promise.resolve(onSubmit(values)).then(close).catch(function (err) {
        errEl.textContent = errMsg(err);
        btn.disabled = false;
      });
    });
    document.body.appendChild(bg);
    var first = form.querySelector('input, textarea, select');
    if (first) first.focus();
  }

  /*
   * Bo chon phan cap Mon hoc -> Chuong -> Bai -> Chu de (cac the <select> lien ket).
   * container: phan tu chua; opts.upTo: cap thap nhat can chon; opts.allowEmpty: cho phep "Tat ca".
   * Tra ve { values(): {subject_id,...}, ready: Promise }.
   */
  function cascadePicker(ctx, container, opts) {
    var esc = ctx.esc;
    var upTo = LEVELS.indexOf(opts.upTo || 'TOPIC');
    var levels = LEVELS.slice(0, upTo + 1);
    var empty = opts.allowEmpty ? '— Tất cả —' : '— Chọn —';
    container.innerHTML = levels.map(function (lv) {
      return '<label>' + LEVEL_TEXT[lv] + '<select data-level="' + lv + '" disabled><option value="">' + empty + '</option></select></label>';
    }).join('');
    var selects = {};
    levels.forEach(function (lv) { selects[lv] = container.querySelector('[data-level="' + lv + '"]'); });

    function load(i, parentId) {
      var lv = levels[i];
      var sel = selects[lv];
      sel.innerHTML = '<option value="">' + empty + '</option>';
      sel.disabled = true;
      for (var j = i + 1; j < levels.length; j++) {
        selects[levels[j]].innerHTML = '<option value="">' + empty + '</option>';
        selects[levels[j]].disabled = true;
      }
      if (i > 0 && !parentId) return Promise.resolve();
      var payload = {};
      if (i > 0) payload[LEVEL_ID[levels[i - 1]]] = Number(parentId);
      return Api.classList(lv, payload).then(function (d) {
        sel.innerHTML = '<option value="">' + empty + '</option>' + (d[LIST_KEY[lv]] || []).map(function (it) {
          return '<option value="' + it.id + '">' + esc(lv === 'SUBJECT' ? it.code + ' – ' + it.name : it.name) + '</option>';
        }).join('');
        sel.disabled = false;
      }).catch(ctx.handleError);
    }
    levels.forEach(function (lv, i) {
      if (i < levels.length - 1) {
        selects[lv].addEventListener('change', function () { load(i + 1, selects[lv].value); });
      }
    });
    return {
      ready: load(0),
      values: function () {
        var v = {};
        levels.forEach(function (lv) { if (selects[lv].value) v[LEVEL_ID[lv]] = Number(selects[lv].value); });
        return v;
      },
      topicName: function () {
        var s = selects.TOPIC;
        return s && s.value ? s.options[s.selectedIndex].text : '';
      }
    };
  }

  /* =====================================================================
   * 1. LUYEN TAP
   * ===================================================================== */
  var practiceFilters = null;   // giu bo loc khi "Luyen tap tiep"

  function viewPractice(ctx) {
    var esc = ctx.esc;
    ctx.app.innerHTML =
      '<h2>Luyện tập</h2>' +
      '<div class="card stack">' +
      '<p class="muted" style="margin:0">Chọn phạm vi câu hỏi muốn luyện. Để trống mục nào nghĩa là lấy tất cả ở mục đó.</p>' +
      '<form class="form" id="pf" novalidate>' +
      '<div class="filter-grid" id="pf-cascade"></div>' +
      '<div class="filter-grid">' +
      '<label>Độ khó<select name="difficulty"><option value="">— Tất cả —</option>' +
      '<option value="EASY">Dễ</option><option value="MEDIUM">Trung bình</option><option value="HARD">Khó</option></select></label>' +
      '<label>Số câu hỏi<input name="num" type="number" min="1" max="50" value="10" required></label>' +
      '</div>' +
      '<div class="form-error" id="pf-err"></div>' +
      '<div><button class="btn" type="submit">Bắt đầu luyện tập</button></div>' +
      '</form></div>';

    var picker = cascadePicker(ctx, document.getElementById('pf-cascade'), { allowEmpty: true });
    var form = document.getElementById('pf');
    if (practiceFilters) {
      form.difficulty.value = practiceFilters.difficulty || '';
      form.num.value = practiceFilters.num;
    }
    form.addEventListener('submit', function (e) {
      e.preventDefault();
      var num = parseInt(form.num.value, 10);
      var errEl = document.getElementById('pf-err');
      if (!(num >= 1 && num <= 50)) { errEl.textContent = 'Số câu hỏi phải từ 1 đến 50'; return; }
      var filters = picker.values();
      if (form.difficulty.value) filters.difficulty = form.difficulty.value;
      practiceFilters = { difficulty: form.difficulty.value, num: num };
      var btn = form.querySelector('button');
      btn.disabled = true;
      Api.practiceStart(filters, num).then(function (d) {
        runPractice(ctx, d);
      }).catch(function (err) {
        errEl.textContent = errMsg(err);
        btn.disabled = false;
        if (err.code === 'UNAUTHORIZED') ctx.handleError(err);
      });
    });
  }

  // Lam bai luyen tap: chon dap an tai cho, nop mot lan (PRACTICE_SUBMIT)
  function runPractice(ctx, d) {
    var esc = ctx.esc;
    var chosen = {};   // question_id -> answer_id

    function render() {
      var done = Object.keys(chosen).length;
      ctx.app.innerHTML =
        '<div class="row spread"><h2 style="margin:0">Luyện tập</h2>' +
        '<span class="muted">Đã chọn <b id="pr-count">' + done + '</b>/' + d.questions.length + ' câu</span></div>' +
        '<div class="stack" style="margin-top:16px">' +
        d.questions.map(function (q, i) {
          return '<div class="card">' +
            '<div class="question-tag">Câu ' + (i + 1) + ' · ' + esc(q.topic) + ' · ' + esc(DIFF[q.difficulty] || q.difficulty) + '</div>' +
            '<div class="question-content">' + esc(q.content) + '</div>' +
            q.answers.map(function (a, k) {
              var sel = chosen[q.question_id] === a.answer_id;
              return '<button class="answer' + (sel ? ' selected' : '') + '" data-q="' + q.question_id + '" data-a="' + a.answer_id + '">' +
                '<span class="key">' + String.fromCharCode(65 + k) + '</span><span>' + esc(a.content) + '</span></button>';
            }).join('') + '</div>';
        }).join('') +
        '<div class="row spread"><button class="btn btn-ghost" id="pr-quit">Bỏ, quay lại</button>' +
        '<button class="btn btn-success" id="pr-submit">Nộp bài</button></div></div>';

      ctx.app.querySelectorAll('[data-q]').forEach(function (b) {
        b.onclick = function () {
          var q = Number(b.getAttribute('data-q'));
          chosen[q] = Number(b.getAttribute('data-a'));
          // Chi cap nhat cac nut cua cau nay, tranh nhay trang
          ctx.app.querySelectorAll('[data-q="' + q + '"]').forEach(function (x) {
            x.classList.toggle('selected', x === b);
          });
          document.getElementById('pr-count').textContent = Object.keys(chosen).length;
        };
      });
      document.getElementById('pr-quit').onclick = function () { viewPractice(ctx); };
      document.getElementById('pr-submit').onclick = submit;
    }

    function submit() {
      var total = d.questions.length;
      var n = Object.keys(chosen).length;
      var go = n < total
        ? ctx.confirmBox('Nộp bài?', 'Bạn mới trả lời ' + n + '/' + total + ' câu. Câu bỏ trống tính là sai.', 'Nộp bài')
        : Promise.resolve(true);
      go.then(function (yes) {
        if (!yes) return;
        var answers = Object.keys(chosen).map(function (q) { return { question_id: Number(q), answer_id: chosen[q] }; });
        Api.practiceSubmit(d.attempt_id, answers).then(function (r) {
          showPracticeResult(ctx, d, chosen, r);
        }).catch(ctx.handleError);
      });
    }
    render();
    window.scrollTo(0, 0);
  }

  function showPracticeResult(ctx, d, chosen, r) {
    var esc = ctx.esc;
    var detail = {};
    (r.details || []).forEach(function (x) { detail[x.question_id] = x; });
    var wrong = 0, blank = 0;
    d.questions.forEach(function (q) {
      if (!chosen[q.question_id]) blank++;
      else if (!(detail[q.question_id] && detail[q.question_id].is_correct)) wrong++;
    });

    ctx.app.innerHTML =
      '<div class="stack">' +
      '<div class="card"><div class="row spread">' +
      '<div><h2 style="margin:0">Kết quả luyện tập</h2>' +
      '<div class="row" style="align-items:flex-end;margin-top:8px"><div class="score-big">' + (Math.round(r.score * 100) / 100).toFixed(2) +
      '</div><div class="muted">/ 10 điểm</div></div></div>' +
      '<div class="stats" style="min-width:320px">' +
      '<div class="stat"><div class="label">Đúng</div><div class="value" style="color:var(--success)">' + r.correct_count + '/' + r.total_questions + '</div></div>' +
      '<div class="stat"><div class="label">Sai</div><div class="value" style="color:var(--danger)">' + wrong + '</div></div>' +
      '<div class="stat"><div class="label">Bỏ trống</div><div class="value">' + blank + '</div></div>' +
      '</div></div>' +
      '<div class="row" style="margin-top:12px"><button class="btn" id="pr-again">Luyện tập tiếp</button></div></div>' +
      d.questions.map(function (q, i) {
        var x = detail[q.question_id] || {};
        var sel = chosen[q.question_id];
        var right = x.correct_answer_id;
        var res = !sel ? 'unanswered' : (x.is_correct ? 'correct' : 'wrong');
        var resText = { correct: '✓ Đúng', wrong: '✗ Sai', unanswered: '— Bỏ trống' }[res];
        return '<div class="card review-q ' + res + '">' +
          '<div class="row spread"><span class="question-tag">Câu ' + (i + 1) + ' · ' + esc(q.topic) + '</span>' +
          '<span class="result-tag ' + res + '">' + resText + '</span></div>' +
          '<div class="question-content">' + esc(q.content) + '</div>' +
          q.answers.map(function (a, k) {
            var cls = 'answer review', note = '';
            if (a.answer_id === right) { cls += ' is-correct'; note = 'Đáp án đúng'; }
            if (a.answer_id === sel) {
              if (a.answer_id !== right) cls += ' is-wrong';
              note = a.answer_id === right ? 'Bạn chọn · Đúng' : 'Bạn chọn · Sai';
            }
            return '<div class="' + cls + '"><span class="key">' + String.fromCharCode(65 + k) + '</span>' +
              '<span style="flex:1">' + esc(a.content) + '</span>' + (note ? '<span class="answer-note">' + note + '</span>' : '') + '</div>';
          }).join('') + '</div>';
      }).join('') + '</div>';
    document.getElementById('pr-again').onclick = function () { viewPractice(ctx); };
    window.scrollTo(0, 0);
  }

  /* =====================================================================
   * 2. HO SO CA NHAN & DOI MAT KHAU
   * ===================================================================== */
  function viewProfile(ctx) {
    var esc = ctx.esc;
    ctx.app.innerHTML = '<h2>Hồ sơ cá nhân</h2><p class="muted">Đang tải...</p>';
    Api.profile().then(function (p) {
      var isAdmin = p.role === 'ADMIN';
      ctx.app.innerHTML =
        '<h2>Hồ sơ cá nhân</h2>' +
        '<div class="profile-grid">' +
        '<div class="card">' +
        '<div class="row"><div class="avatar">' + esc((p.username || '?').charAt(0).toUpperCase()) + '</div>' +
        '<div><div style="font-size:20px;font-weight:700">' + esc(p.username) + '</div>' +
        '<span class="badge ' + (isAdmin ? 'role-admin' : 'role-user') + '">' + (isAdmin ? 'Quản trị viên' : 'Học sinh') + '</span></div></div>' +
        '<table class="kv" style="margin-top:16px">' +
        '<tr><th>Mã người dùng</th><td>#' + esc(p.user_id) + '</td></tr>' +
        '<tr><th>Tên đăng nhập</th><td>' + esc(p.username) + '</td></tr>' +
        '<tr><th>Vai trò</th><td>' + esc(p.role) + '</td></tr>' +
        '<tr><th>Ngày tạo tài khoản</th><td>' + fmtDb(p.created_at) + '</td></tr>' +
        '<tr><th>Địa chỉ IP phiên hiện tại</th><td>' + esc(p.ip_address || '—') + '</td></tr>' +
        '</table></div>' +
        '<div class="card"><h3>Đổi mật khẩu</h3>' +
        '<form class="form" id="pw" novalidate>' +
        '<label>Mật khẩu hiện tại<input name="cur" type="password" autocomplete="current-password" required></label>' +
        '<label>Mật khẩu mới<input name="pw1" type="password" autocomplete="new-password" required minlength="8">' +
        '<span class="hint">Tối thiểu 8 ký tự, khác mật khẩu hiện tại.</span></label>' +
        '<label>Nhập lại mật khẩu mới<input name="pw2" type="password" autocomplete="new-password" required></label>' +
        '<div class="form-error" id="pw-err"></div>' +
        '<div><button class="btn" type="submit">Đổi mật khẩu</button></div>' +
        '</form></div></div>';

      var f = document.getElementById('pw');
      f.addEventListener('submit', function (e) {
        e.preventDefault();
        var errEl = document.getElementById('pw-err');
        errEl.textContent = '';
        if (f.pw1.value.length < 8) { errEl.textContent = 'Mật khẩu mới phải có tối thiểu 8 ký tự'; return; }
        if (f.pw1.value === f.cur.value) { errEl.textContent = 'Mật khẩu mới phải khác mật khẩu hiện tại'; return; }
        if (f.pw1.value !== f.pw2.value) { errEl.textContent = 'Mật khẩu nhập lại không khớp'; return; }
        var btn = f.querySelector('button');
        btn.disabled = true;
        Api.changePassword(f.cur.value, f.pw1.value).then(function () {
          f.reset();
          ctx.toast('Đổi mật khẩu thành công', 'success');
        }).catch(function (err) {
          errEl.textContent = err.code === 'INVALID_CREDENTIALS' ? 'Mật khẩu hiện tại không đúng'
            : err.code === 'INVALID_PAYLOAD' ? 'Mật khẩu mới không hợp lệ (tối thiểu 8 ký tự)' : errMsg(err);
          if (err.code === 'UNAUTHORIZED') ctx.handleError(err);
        }).finally(function () { btn.disabled = false; });
      });
    }).catch(ctx.handleError);
  }

  /* =====================================================================
   * 3. QUAN TRI NGAN HANG CAU HOI & PHAN LOAI (ADMIN)
   * ===================================================================== */
  var qb = null;   // trang thai man hinh ngan hang cau hoi

  function viewQuestionBank(ctx) {
    if (!ctx.isAdmin()) { ctx.app.innerHTML = '<div class="card empty">Chỉ quản trị viên mới truy cập được trang này.</div>'; return; }
    qb = {
      filter: null,      // { level, id, label } hoac { unassigned: true } hoac null = tat ca da phan loai
      difficulty: '',
      offset: 0,
      limit: 15,
      open: {}           // node da mo: 'SUBJECT:1' -> true
    };
    ctx.app.innerHTML =
      '<div class="row spread"><h2 style="margin:0">Ngân hàng câu hỏi & Phân loại</h2>' +
      '<button class="btn" id="qb-new">+ Thêm câu hỏi</button></div>' +
      '<div class="qb-layout">' +
      '<div class="card qb-tree"><div class="row spread"><h3 style="margin:0">Cây phân loại</h3>' +
      '<button class="btn btn-sm btn-ghost" id="qb-add-subject">+ Môn học</button></div>' +
      '<div class="tree-node tree-all" data-select="ALL">📚 Tất cả câu hỏi đã phân loại</div>' +
      '<div class="tree-node tree-all" data-select="UNASSIGNED">📥 Câu hỏi chưa phân loại</div>' +
      '<div id="qb-tree"></div></div>' +
      '<div class="card"><div class="row spread"><h3 style="margin:0" id="qb-title">Câu hỏi</h3>' +
      '<label class="inline">Độ khó <select id="qb-diff"><option value="">Tất cả</option><option value="EASY">Dễ</option>' +
      '<option value="MEDIUM">Trung bình</option><option value="HARD">Khó</option></select></label></div>' +
      '<div id="qb-list" style="margin-top:12px"><p class="muted">Đang tải...</p></div></div>' +
      '</div>';

    document.getElementById('qb-new').onclick = function () { questionForm(ctx, null); };
    document.getElementById('qb-add-subject').onclick = function () { classForm(ctx, 'SUBJECT', null, null); };
    document.getElementById('qb-diff').onchange = function () { qb.difficulty = this.value; qb.offset = 0; loadQuestions(ctx); };
    document.getElementById('qb-tree').parentNode.addEventListener('click', function (e) { onTreeClick(ctx, e); });
    document.getElementById('qb-list').addEventListener('click', function (e) { onListClick(ctx, e); });

    renderTree(ctx);
    loadQuestions(ctx);
  }

  /* ---- Cay phan loai ---- */

  // Ve mot cap (va de quy cac node dang mo)
  function renderLevel(ctx, level, parentId, depth) {
    var esc = ctx.esc;
    var payload = {};
    if (depth > 0) payload[LEVEL_ID[LEVELS[depth - 1]]] = parentId;
    return Api.classList(level, payload).then(function (d) {
      var items = d[LIST_KEY[level]] || [];
      var child = LEVELS[depth + 1];
      return Promise.all(items.map(function (it) {
        var key = level + ':' + it.id;
        var isOpen = !!qb.open[key];
        var label = level === 'SUBJECT' ? it.code + ' – ' + it.name
          : (level === 'TOPIC' ? it.name : (it.order_index ? it.order_index + '. ' : '') + it.name);
        var selected = qb.filter && qb.filter.level === level && qb.filter.id === it.id;
        var head =
          '<div class="tree-node depth-' + depth + (selected ? ' selected' : '') + '" data-select="' + key + '" data-label="' + esc(label) + '">' +
          (child ? '<span class="twisty" data-toggle="' + key + '">' + (isOpen ? '▾' : '▸') + '</span>' : '<span class="twisty"></span>') +
          '<span class="tree-label">' + esc(label) + '</span>' +
          '<span class="tree-count" title="' + (child ? 'Số ' + LEVEL_TEXT[child].toLowerCase() : 'Số câu hỏi') + '">' + (it[CHILD_COUNT[level]] || 0) + '</span>' +
          '<span class="tree-actions">' +
          (child ? '<button class="icon-btn" title="Thêm ' + LEVEL_TEXT[child].toLowerCase() + '" data-add="' + key + '">＋</button>' : '') +
          '<button class="icon-btn" title="Sửa" data-edit="' + key + '">✎</button>' +
          '<button class="icon-btn danger" title="Xoá" data-del="' + key + '">🗑</button>' +
          '</span></div>';
        if (!child || !isOpen) return head;
        return renderLevel(ctx, child, it.id, depth + 1).then(function (inner) {
          return head + (inner || '<div class="tree-empty depth-' + (depth + 1) + '">Chưa có ' + LEVEL_TEXT[child].toLowerCase() + '</div>');
        });
      })).then(function (parts) {
        // Luu du lieu node de sua nhanh
        items.forEach(function (it) { qb.nodes = qb.nodes || {}; qb.nodes[level + ':' + it.id] = { level: level, data: it, parentId: parentId }; });
        return parts.join('');
      });
    });
  }

  function renderTree(ctx) {
    var box = document.getElementById('qb-tree');
    if (!box) return;
    renderLevel(ctx, 'SUBJECT', null, 0).then(function (html) {
      box.innerHTML = html || '<div class="tree-empty">Chưa có môn học. Bấm "+ Môn học" để tạo.</div>';
      document.querySelectorAll('.tree-all').forEach(function (n) {
        var v = n.getAttribute('data-select');
        n.classList.toggle('selected', !!((v === 'ALL' && !qb.filter) || (v === 'UNASSIGNED' && qb.filter && qb.filter.unassigned)));
      });
    }).catch(ctx.handleError);
  }

  function onTreeClick(ctx, e) {
    var t = e.target.closest('[data-toggle],[data-add],[data-edit],[data-del],[data-select]');
    if (!t) return;
    var key;
    if ((key = t.getAttribute('data-toggle'))) {
      qb.open[key] = !qb.open[key];
      renderTree(ctx);
    } else if ((key = t.getAttribute('data-add'))) {
      var parent = qb.nodes[key];
      var childLevel = LEVELS[LEVELS.indexOf(parent.level) + 1];
      qb.open[key] = true;
      classForm(ctx, childLevel, null, parent);
    } else if ((key = t.getAttribute('data-edit'))) {
      classForm(ctx, qb.nodes[key].level, qb.nodes[key], null);
    } else if ((key = t.getAttribute('data-del'))) {
      deleteClass(ctx, qb.nodes[key]);
    } else if ((key = t.getAttribute('data-select'))) {
      if (key === 'ALL') qb.filter = null;
      else if (key === 'UNASSIGNED') qb.filter = { unassigned: true };
      else {
        var n = qb.nodes[key];
        qb.filter = { level: n.level, id: n.data.id, label: LEVEL_TEXT[n.level] + ': ' + t.getAttribute('data-label') };
      }
      qb.offset = 0;
      renderTree(ctx);
      loadQuestions(ctx);
    }
  }

  // Them / sua mot muc phan loai
  function classForm(ctx, level, node, parent) {
    var it = node ? node.data : {};
    var fields = [];
    if (level === 'SUBJECT') fields.push({ name: 'code', label: 'Mã môn', value: it.code, required: true, hint: 'Ví dụ: IT4062' });
    if (level === 'CHAPTER' || level === 'LESSON') {
      var nextIndex = parent ? (parent.data[CHILD_COUNT[parent.level]] || 0) + 1 : 1;
      fields.push({ name: 'order_index', label: 'Thứ tự', type: 'number', min: 1, value: node ? it.order_index : nextIndex, required: true });
    }
    fields.push({ name: 'name', label: 'Tên ' + LEVEL_TEXT[level].toLowerCase(), value: it.name, required: true });
    fields.push({ name: 'description', label: 'Mô tả (không bắt buộc)', type: 'textarea', value: it.description });

    var title = (node ? 'Sửa ' : 'Thêm ') + LEVEL_TEXT[level].toLowerCase() +
      (parent ? ' vào "' + parent.data.name + '"' : '');
    formModal(ctx, title, fields, function (v) {
      var payload = { name: v.name };
      if (v.description) payload.description = v.description;
      if (v.code) payload.code = v.code;
      if (v.order_index != null) payload.order_index = v.order_index;
      var req;
      if (node) {
        payload[LEVEL_ID[level]] = it.id;
        req = Api.classUpdate(level, payload);
      } else {
        if (parent) payload[LEVEL_ID[parent.level]] = parent.data.id;
        req = Api.classCreate(level, payload);
      }
      return req.then(function () {
        ctx.toast((node ? 'Đã cập nhật ' : 'Đã thêm ') + LEVEL_TEXT[level].toLowerCase(), 'success');
        renderTree(ctx);
        loadQuestions(ctx);
      });
    });
  }

  function deleteClass(ctx, node) {
    var lv = LEVEL_TEXT[node.level].toLowerCase();
    ctx.confirmBox('Xoá ' + lv + '?', 'Xoá "' + node.data.name + '". Chỉ xoá được khi bên trong không còn mục con hay câu hỏi.', 'Xoá')
      .then(function (yes) {
        if (!yes) return;
        var p = {};
        p[LEVEL_ID[node.level]] = node.data.id;
        Api.classDelete(node.level, p).then(function () {
          ctx.toast('Đã xoá ' + lv, 'success');
          if (qb.filter && qb.filter.level === node.level && qb.filter.id === node.data.id) qb.filter = null;
          renderTree(ctx);
          loadQuestions(ctx);
        }).catch(function (err) { ctx.toast(errMsg(err), 'error'); });
      });
  }

  /* ---- Danh sach cau hoi ---- */

  function loadQuestions(ctx) {
    var esc = ctx.esc;
    var list = document.getElementById('qb-list');
    if (!list) return;
    var title = !qb.filter ? 'Tất cả câu hỏi đã phân loại'
      : qb.filter.unassigned ? 'Câu hỏi chưa phân loại' : qb.filter.label;
    document.getElementById('qb-title').textContent = title;
    document.getElementById('qb-diff').disabled = !!(qb.filter && qb.filter.unassigned);

    var req;
    if (qb.filter && qb.filter.unassigned) {
      req = Api.questionUnassigned(qb.limit, qb.offset);
    } else {
      var f = { limit: qb.limit, offset: qb.offset };
      if (qb.filter) f[LEVEL_ID[qb.filter.level]] = qb.filter.id;
      if (qb.difficulty) f.difficulty = qb.difficulty;
      req = Api.questionClassList(f);
    }
    req.then(function (d) {
      var qs = d.questions || [];
      var total = d.total != null ? d.total : qs.length;
      qb.rows = {};
      qs.forEach(function (q) { qb.rows[q.id] = q; });
      if (!qs.length) {
        list.innerHTML = '<div class="empty">Không có câu hỏi nào.</div>';
        return;
      }
      var page = Math.floor(qb.offset / qb.limit) + 1;
      var pages = Math.max(1, Math.ceil(total / qb.limit));
      list.innerHTML =
        '<table class="qtable"><thead><tr><th>#</th><th>Nội dung</th><th>Độ khó</th><th>Phân loại</th><th>Số đáp án</th><th></th></tr></thead><tbody>' +
        qs.map(function (q) {
          var path = q.topic_id
            ? esc([q.subject_code, q.chapter_name, q.lesson_name, q.topic_name].filter(Boolean).join(' › '))
            : '<span class="muted">Chưa phân loại</span>';
          return '<tr><td class="muted">' + q.id + '</td>' +
            '<td class="qcontent">' + esc(q.content) + '</td>' +
            '<td>' + diffBadge(esc, q.difficulty) + '</td>' +
            '<td class="qpath">' + path + '</td>' +
            '<td>' + (q.answer_count != null ? q.answer_count : '—') + '</td>' +
            '<td class="qactions">' +
            '<button class="btn btn-sm btn-ghost" data-qedit="' + q.id + '">Sửa</button>' +
            '<button class="btn btn-sm btn-ghost" data-qassign="' + q.id + '">' + (q.topic_id ? 'Đổi phân loại' : 'Phân loại') + '</button>' +
            (q.topic_id ? '<button class="btn btn-sm btn-ghost" data-qunassign="' + q.id + '">Bỏ phân loại</button>' : '') +
            '<button class="btn btn-sm btn-danger" data-qdel="' + q.id + '">Xoá</button></td></tr>';
        }).join('') + '</tbody></table>' +
        '<div class="row spread pager"><span class="muted">Tổng ' + total + ' câu · Trang ' + page + '/' + pages + '</span>' +
        '<div class="row"><button class="btn btn-sm btn-ghost" data-page="-1"' + (page <= 1 ? ' disabled' : '') + '>← Trước</button>' +
        '<button class="btn btn-sm btn-ghost" data-page="1"' + (page >= pages ? ' disabled' : '') + '>Sau →</button></div></div>';
    }).catch(function (err) {
      list.innerHTML = '<div class="empty">Không tải được danh sách câu hỏi.</div>';
      ctx.handleError(err);
    });
  }

  function onListClick(ctx, e) {
    var t = e.target.closest('button');
    if (!t) return;
    var id;
    if (t.hasAttribute('data-page')) {
      qb.offset = Math.max(0, qb.offset + Number(t.getAttribute('data-page')) * qb.limit);
      loadQuestions(ctx);
    } else if ((id = t.getAttribute('data-qedit'))) {
      questionForm(ctx, Number(id));
    } else if ((id = t.getAttribute('data-qassign'))) {
      assignForm(ctx, qb.rows[id]);
    } else if ((id = t.getAttribute('data-qunassign'))) {
      Api.questionUnassign(Number(id)).then(function () {
        ctx.toast('Đã bỏ phân loại câu #' + id, 'success');
        renderTree(ctx);
        loadQuestions(ctx);
      }).catch(function (err) { ctx.toast(errMsg(err), 'error'); });
    } else if ((id = t.getAttribute('data-qdel'))) {
      ctx.confirmBox('Xoá câu hỏi #' + id + '?', 'Câu hỏi và các đáp án sẽ bị xoá khỏi ngân hàng.', 'Xoá').then(function (yes) {
        if (!yes) return;
        Api.questionDelete(Number(id)).then(function () {
          ctx.toast('Đã xoá câu hỏi #' + id, 'success');
          renderTree(ctx);
          loadQuestions(ctx);
        }).catch(function (err) { ctx.toast(errMsg(err), 'error'); });
      });
    }
  }

  // Gan cau hoi vao mot chu de
  function assignForm(ctx, q) {
    var esc = ctx.esc;
    var bg = document.createElement('div');
    bg.className = 'modal-bg';
    bg.innerHTML =
      '<div class="card modal form"><h3>Phân loại câu hỏi #' + q.id + '</h3>' +
      '<p class="muted" style="margin:0">' + esc(q.content) + '</p>' +
      '<div class="stack" id="as-cascade"></div><div class="form-error"></div>' +
      '<div class="row" style="justify-content:flex-end"><button class="btn btn-ghost" data-act="cancel">Huỷ</button>' +
      '<button class="btn" data-act="ok">Lưu phân loại</button></div></div>';
    document.body.appendChild(bg);
    var picker = cascadePicker(ctx, bg.querySelector('#as-cascade'), {});
    bg.addEventListener('click', function (e) {
      var act = e.target.getAttribute('data-act');
      if (e.target === bg || act === 'cancel') bg.remove();
      if (act !== 'ok') return;
      var v = picker.values();
      if (!v.topic_id) { bg.querySelector('.form-error').textContent = 'Hãy chọn đến cấp Chủ đề'; return; }
      Api.questionAssign(q.id, v.topic_id).then(function () {
        bg.remove();
        ctx.toast('Đã phân loại câu #' + q.id, 'success');
        renderTree(ctx);
        loadQuestions(ctx);
      }).catch(function (err) { bg.querySelector('.form-error').textContent = errMsg(err); });
    });
  }

  // Them (id = null) hoac sua cau hoi va dap an
  function questionForm(ctx, id) {
    var esc = ctx.esc;
    var load = id ? Api.questionDetail(id) : Promise.resolve({
      content: '', topic: '', difficulty: 'MEDIUM',
      answers: [{ content: '', is_correct: 1 }, { content: '', is_correct: 0 }, { content: '', is_correct: 0 }, { content: '', is_correct: 0 }]
    });
    load.then(function (q) {
      var bg = document.createElement('div');
      bg.className = 'modal-bg';
      bg.innerHTML =
        '<form class="card modal modal-wide form" novalidate><h3>' + (id ? 'Sửa câu hỏi #' + id : 'Thêm câu hỏi') + '</h3>' +
        '<label>Nội dung câu hỏi<textarea name="content" rows="3" required>' + esc(q.content) + '</textarea></label>' +
        '<div class="filter-grid">' +
        '<label>Độ khó<select name="difficulty">' + ['EASY', 'MEDIUM', 'HARD'].map(function (d) {
          return '<option value="' + d + '"' + (q.difficulty === d ? ' selected' : '') + '>' + DIFF[d] + '</option>';
        }).join('') + '</select></label>' +
        '<label>Chủ đề (nhãn văn bản)<input name="topic" value="' + esc(q.topic) + '" placeholder="Tự điền theo chủ đề đã chọn"></label>' +
        '</div>' +
        (id ? '' : '<div class="subtle-box"><div class="muted" style="margin-bottom:6px">Phân loại ngay (không bắt buộc)</div><div class="filter-grid" id="qf-cascade"></div></div>') +
        '<div><div class="row spread"><b>Đáp án</b><span class="muted">Chọn ● cho đáp án đúng (đúng 1 đáp án)</span></div>' +
        '<div id="qf-answers" class="stack" style="margin-top:8px"></div>' +
        '<button type="button" class="btn btn-sm btn-ghost" id="qf-add" style="margin-top:8px">+ Thêm đáp án</button></div>' +
        '<div class="form-error"></div>' +
        '<div class="row" style="justify-content:flex-end"><button type="button" class="btn btn-ghost" data-act="cancel">Huỷ</button>' +
        '<button type="submit" class="btn">' + (id ? 'Lưu thay đổi' : 'Thêm câu hỏi') + '</button></div></form>';
      document.body.appendChild(bg);

      var form = bg.querySelector('form');
      var errEl = bg.querySelector('.form-error');
      var answers = q.answers.map(function (a) { return { content: a.content, ok: !!a.is_correct }; });
      var picker = id ? null : cascadePicker(ctx, bg.querySelector('#qf-cascade'), { allowEmpty: true });

      function drawAnswers() {
        var box = bg.querySelector('#qf-answers');
        box.innerHTML = answers.map(function (a, i) {
          return '<div class="answer-edit"><input type="radio" name="correct" value="' + i + '"' + (a.ok ? ' checked' : '') + ' title="Đáp án đúng">' +
            '<span class="key">' + String.fromCharCode(65 + i) + '</span>' +
            '<input class="ans" data-i="' + i + '" value="' + esc(a.content) + '" placeholder="Nội dung đáp án ' + String.fromCharCode(65 + i) + '">' +
            '<button type="button" class="icon-btn danger" data-rm="' + i + '" title="Xoá đáp án"' + (answers.length <= 2 ? ' disabled' : '') + '>✕</button></div>';
        }).join('');
        bg.querySelector('#qf-add').disabled = answers.length >= 6;
      }
      function syncAnswers() {
        bg.querySelectorAll('.ans').forEach(function (inp) { answers[Number(inp.getAttribute('data-i'))].content = inp.value; });
        var c = form.querySelector('input[name=correct]:checked');
        answers.forEach(function (a, i) { a.ok = c ? Number(c.value) === i : false; });
      }
      drawAnswers();

      bg.addEventListener('click', function (e) {
        if (e.target === bg || e.target.getAttribute('data-act') === 'cancel') { bg.remove(); return; }
        if (e.target.id === 'qf-add') { syncAnswers(); answers.push({ content: '', ok: false }); drawAnswers(); }
        var rm = e.target.getAttribute('data-rm');
        if (rm !== null) { syncAnswers(); answers.splice(Number(rm), 1); if (!answers.some(function (a) { return a.ok; })) answers[0].ok = true; drawAnswers(); }
      });

      form.addEventListener('submit', function (e) {
        e.preventDefault();
        syncAnswers();
        var content = form.content.value.trim();
        var cls = picker ? picker.values() : {};
        var topic = form.topic.value.trim() || (picker ? picker.topicName() : '');
        var list = answers.map(function (a) { return { content: a.content.trim(), is_correct: a.ok ? 1 : 0 }; });
        if (!content) { errEl.textContent = 'Vui lòng nhập nội dung câu hỏi'; return; }
        if (!topic) { errEl.textContent = 'Vui lòng nhập nhãn chủ đề hoặc chọn chủ đề ở phần phân loại'; return; }
        if (list.some(function (a) { return !a.content; })) { errEl.textContent = 'Không được để trống nội dung đáp án'; return; }
        if (list.filter(function (a) { return a.is_correct; }).length !== 1) { errEl.textContent = 'Phải có đúng 1 đáp án đúng'; return; }

        var data = { content: content, topic: topic, difficulty: form.difficulty.value, answers: list };
        if (cls.topic_id) data.topic_id = cls.topic_id;
        var btn = form.querySelector('[type=submit]');
        btn.disabled = true;
        (id ? Api.questionUpdate(id, data) : Api.questionCreate(data)).then(function () {
          bg.remove();
          ctx.toast(id ? 'Đã lưu câu hỏi #' + id : 'Đã thêm câu hỏi', 'success');
          renderTree(ctx);
          loadQuestions(ctx);
        }).catch(function (err) { errEl.textContent = errMsg(err); btn.disabled = false; });
      });
      form.content.focus();
    }).catch(function (err) { ctx.toast(errMsg(err), 'error'); });
  }

  /* =====================================================================
   * 4. NHAT KY HOAT DONG (ADMIN)
   * ===================================================================== */
  var ACTION_TEXT = {
    AUTH_REGISTER: 'Đăng ký', AUTH_LOGIN: 'Đăng nhập', AUTH_LOGOUT: 'Đăng xuất', AUTH_PROFILE: 'Xem hồ sơ', AUTH_UPDATE: 'Đổi mật khẩu',
    PRACTICE_START: 'Bắt đầu luyện tập', PRACTICE_SUBMIT: 'Nộp bài luyện tập',
    QUESTION_LIST: 'Xem danh sách câu hỏi', QUESTION_CREATE: 'Tạo câu hỏi', QUESTION_DETAIL: 'Xem chi tiết câu hỏi',
    QUESTION_UPDATE: 'Sửa câu hỏi', QUESTION_DELETE: 'Xoá câu hỏi',
    QUESTION_CLASS_ASSIGN: 'Phân loại câu hỏi', QUESTION_CLASS_UNASSIGN: 'Bỏ phân loại câu hỏi',
    ROOM_CREATE: 'Tạo phòng thi', ROOM_JOIN: 'Tham gia phòng', ROOM_START: 'Mở phòng thi', ROOM_FINISH: 'Kết thúc phòng thi',
    EXAM_START: 'Bắt đầu thi', EXAM_ANSWER: 'Chọn đáp án', EXAM_SUBMIT: 'Nộp bài thi', EXAM_RESULT: 'Xem kết quả',
    EXAM_HISTORY: 'Xem lịch sử thi', EXAM_REVIEW: 'Xem lại bài', ROOM_RESULT: 'Xem kết quả phòng', LOG_LIST: 'Xem nhật ký'
  };
  function actionGroup(a) { return (a || '').split('_')[0].toLowerCase(); }

  // Mo ta hanh dong: tra bang ACTION_TEXT, neu khong co thi ghep tu dong tu + doi tuong
  var OBJ_TEXT = { SUBJECT: 'môn học', CHAPTER: 'chương', LESSON: 'bài', TOPIC: 'chủ đề', QUESTION_CLASS: 'phân loại câu hỏi', QUESTION: 'câu hỏi', ROOM: 'phòng thi' };
  var VERB_TEXT = { LIST: 'Xem danh sách', GET: 'Xem', CREATE: 'Tạo', UPDATE: 'Sửa', DELETE: 'Xoá', UNASSIGNED: 'Xem câu hỏi chưa phân loại' };
  function describeAction(a) {
    if (ACTION_TEXT[a]) return ACTION_TEXT[a];
    var m = /^(.*)_([A-Z]+)$/.exec(a || '');
    if (!m || !VERB_TEXT[m[2]]) return '';
    if (m[2] === 'UNASSIGNED') return VERB_TEXT.UNASSIGNED;
    return VERB_TEXT[m[2]] + (OBJ_TEXT[m[1]] ? ' ' + OBJ_TEXT[m[1]] : '');
  }

  var logState = null;

  function viewLogs(ctx) {
    var esc = ctx.esc;
    if (!ctx.isAdmin()) { ctx.app.innerHTML = '<div class="card empty">Chỉ quản trị viên mới truy cập được trang này.</div>'; return; }
    logState = { user_id: '', action: '', offset: 0, limit: 30 };
    ctx.app.innerHTML =
      '<div class="row spread"><h2 style="margin:0">Nhật ký hoạt động</h2>' +
      '<button class="btn btn-ghost" id="lg-reload">Tải lại</button></div>' +
      '<div class="card" style="margin-top:16px"><form class="row" id="lg-filter">' +
      '<label class="inline">Mã người dùng <input name="uid" type="number" min="1" placeholder="Tất cả" style="width:110px"></label>' +
      '<label class="inline">Hành động <input name="action" list="lg-actions" placeholder="Tất cả" style="width:220px"></label>' +
      '<datalist id="lg-actions">' + Object.keys(ACTION_TEXT).map(function (a) {
        return '<option value="' + a + '">' + esc(ACTION_TEXT[a]) + '</option>';
      }).join('') + '</datalist>' +
      '<button class="btn btn-sm" type="submit">Lọc</button>' +
      '<button class="btn btn-sm btn-ghost" type="button" id="lg-clear">Xoá lọc</button></form></div>' +
      '<div class="card" style="margin-top:16px" id="lg-list"><p class="muted">Đang tải...</p></div>';

    var f = document.getElementById('lg-filter');
    f.addEventListener('submit', function (e) {
      e.preventDefault();
      logState.user_id = f.uid.value;
      logState.action = f.action.value.trim().toUpperCase();
      logState.offset = 0;
      loadLogs(ctx);
    });
    document.getElementById('lg-clear').onclick = function () {
      f.reset();
      logState.user_id = '';
      logState.action = '';
      logState.offset = 0;
      loadLogs(ctx);
    };
    document.getElementById('lg-reload').onclick = function () { loadLogs(ctx); };
    document.getElementById('lg-list').addEventListener('click', function (e) {
      var t = e.target.closest('[data-uid],[data-act],[data-page]');
      if (!t) return;
      if (t.hasAttribute('data-uid')) { f.uid.value = t.getAttribute('data-uid'); logState.user_id = f.uid.value; }
      if (t.hasAttribute('data-act')) { f.action.value = t.getAttribute('data-act'); logState.action = f.action.value; }
      if (t.hasAttribute('data-page')) logState.offset = Math.max(0, logState.offset + Number(t.getAttribute('data-page')) * logState.limit);
      else logState.offset = 0;
      loadLogs(ctx);
    });
    loadLogs(ctx);
  }

  function loadLogs(ctx) {
    var esc = ctx.esc;
    var box = document.getElementById('lg-list');
    if (!box) return;
    // Lay du 1 dong de biet con trang sau khong (server khong tra tong so)
    var filters = { limit: logState.limit + 1, offset: logState.offset };
    if (logState.user_id) filters.user_id = Number(logState.user_id);
    if (logState.action) filters.action = logState.action;
    Api.logList(filters).then(function (d) {
      var logs = d.logs || [];
      var hasNext = logs.length > logState.limit;
      logs = logs.slice(0, logState.limit);
      var page = Math.floor(logState.offset / logState.limit) + 1;
      if (!logs.length) {
        box.innerHTML = '<div class="empty">Không có bản ghi nào' + (logState.offset ? ' ở trang này' : '') + '.</div>' +
          (logState.offset ? '<div class="row"><button class="btn btn-sm btn-ghost" data-page="-1">← Trang trước</button></div>' : '');
        return;
      }
      box.innerHTML =
        '<table><thead><tr><th>#</th><th>Thời gian</th><th>Người dùng</th><th>Hành động</th><th>Mô tả</th></tr></thead><tbody>' +
        logs.map(function (l) {
          return '<tr><td class="muted">' + l.id + '</td><td>' + fmtDb(l.created_at) + '</td>' +
            '<td>' + (l.user_id ? '<a href="javascript:void 0" data-uid="' + l.user_id + '" title="Lọc theo người dùng này">' +
              esc(l.username || ('#' + l.user_id)) + '</a> <span class="muted">#' + l.user_id + '</span>' : '<span class="muted">Khách</span>') + '</td>' +
            '<td><a href="javascript:void 0" class="badge act-' + esc(actionGroup(l.action)) + '" data-act="' + esc(l.action) + '" title="Lọc theo hành động này">' +
              esc(l.action) + '</a></td>' +
            '<td>' + esc(describeAction(l.action)) + '</td></tr>';
        }).join('') + '</tbody></table>' +
        '<div class="row spread pager"><span class="muted">Trang ' + page + '</span><div class="row">' +
        '<button class="btn btn-sm btn-ghost" data-page="-1"' + (page <= 1 ? ' disabled' : '') + '>← Mới hơn</button>' +
        '<button class="btn btn-sm btn-ghost" data-page="1"' + (hasNext ? '' : ' disabled') + '>Cũ hơn →</button></div></div>';
    }).catch(function (err) {
      box.innerHTML = '<div class="empty">' + esc(errMsg(err)) + '</div>';
      if (err.code === 'UNAUTHORIZED') ctx.handleError(err);
    });
  }

  return {
    practice: viewPractice,
    profile: viewProfile,
    'admin/questions': viewQuestionBank,
    'admin/logs': viewLogs
  };
})();

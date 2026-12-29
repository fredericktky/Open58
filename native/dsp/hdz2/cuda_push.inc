// (Open58) FrontEnd::push_gpu: part of frontend.cpp, whose constants and rules it goes by.
//
// The GPU does the arithmetic on samples and symbols (cuda_symbols.h), this what decides: as push and equalize_in, with
// track()'s steps from the few carriers those need. A batch goes there twice. First its samples in, and the symbols
// transformed that are expected in it: where they lie is known before the batch is (sym_t_, drift_), to a small part of a
// sample, and what each symbol's pilots then say of it is made up for by a turn along its carriers, as it is for the
// part of a sample a window is off. Then, with every symbol's place, phase and pilot cycle settled, their cells. A lock,
// and where the symbols are after samples went missing, the CPU finds itself (acquire, prefix_move), from samples it asks
// for.
FrontEnd::~FrontEnd() = default;

void FrontEnd::gpu_forget() {
  for (Gpu::Kept &k : gpu_->kept) k.any = false;
}

bool FrontEnd::push_gpu(std::span<const hdz::IqPart> parts, bool pinned, std::span<const LostSpan> lost, const FrameFn &on_frame) {
  if (!gpu_) {
    if (gpu_none_ || ny_) return false;
    gpu_ = std::make_unique<Gpu>();
    if (!gpu_->dev.init(offset_hz_, ants_, band_, dc_corner_hz_)) {
      gpu_.reset(), gpu_none_ = true;
      return false;
    }
  }
  if (gpu_batch(parts, pinned, lost, on_frame)) return true;
  // the GPU failed: the CPU goes on from here, from a new lock
  if (locked_) unlock();
  acq_from_ = ny_;
  gpu_.reset(), gpu_none_ = true;
  return false;
}

bool FrontEnd::gpu_batch(std::span<const hdz::IqPart> parts, bool pinned, std::span<const LostSpan> lost, const FrameFn &on_frame) {
  Gpu &g = *gpu_;
  size_t pairs = 0;
  for (const hdz::IqPart &p : parts) pairs += p.pairs;
  const uint64_t before = g.dev.pairs(), after = g.dev.samples_after(pairs);
  const auto out_of = [&](uint64_t in) { return (in * uint64_t(msps(band_)) + 39) / 40; };  // (an input's first output)
  std::vector<LostSpan> spans;
  for (const LostSpan &l : lost) {
    spans.push_back({size_t(before + l.from), l.n});
    lost_.add(out_of(before + l.from), size_t(out_of(before + l.from + l.n) - out_of(before + l.from)));
  }
  if (locked_) gpu_expect(after);
  else g.spec.clear(), g.next = 0;
  int extras = 0;
  for (const cuda::Spec &s : g.spec) extras += s.extra >= 0;
  if (!g.dev.take(parts, pinned, spans, g.spec, extras, float(-2 * M_PI * g.cfo / fs_))) return false;
  ny_ = after;
  // Beside another channel's signal the prefix can look right where there are no symbols to read: locks lost within some
  // symbols, or windows that never settle, time and again, each a trip to the GPU or several. So where no frame has come
  // for ten batches (50 ms), one gets a few trips and the rest of it goes.
  if (const uint64_t f = frames_; f != g.frames) g.frames = f, g.idle = 0;
  else g.idle++;
  g.trips = 0;
  for (;;) {
    while (!locked_) {
      const uint64_t need = uint64_t(ACQ_SYMS) * T + N + CP;
      if (ny_ > GPU_BACK && acq_from_ < ny_ - GPU_BACK) acq_from_ = ny_ - GPU_BACK;  // (as acquire has it)
      if (ny_ < acq_from_ + need) return true;
      if (!gpu_samples(acq_from_, ny_)) return false;  // (all there are: the next tries' too, in one trip)
      if (!acquire()) continue;  // (it goes on to the next place)
      g.spec.clear(), g.next = 0;
    }
    if (!gpu_track(on_frame)) return false;
    if (locked_) return true;  // waiting for samples
    if (g.idle > 10 && g.trips > 3) {
      acq_from_ = ny_;
      return true;
    }
  }
}

// The band's samples from <= i < to in the CPU's ring as well.
bool FrontEnd::gpu_samples(uint64_t from, uint64_t to) {
  Gpu &g = *gpu_;
  if (from >= g.have_from && to <= g.have_to) return true;
  const bool follows = from >= g.have_from && from <= g.have_to && to - g.have_from <= RING;
  const uint64_t at = follows ? g.have_to : from;
  const size_t n = size_t(to - at);
  const cf *y;
  if (!g.dev.samples_at(at, n, y)) return false;
  for (int x = 0; x < ants_; x++) {
    const cf *const s = y + size_t(x) * n;
    for (size_t i = 0; i < n; i += 4) {
      f4 re = {}, im = {};
      const size_t m = std::min<size_t>(4, n - i);
      for (size_t k = 0; k < m; k++) re[int(k)] = s[i + k].real(), im[int(k)] = s[i + k].imag();
      const w8 h = to_halves(re, im);
      for (size_t k = 0; k < m; k++) {
        const size_t r = (at + i + k) & (RING - 1);
        ring_[x].re[r] = uint16_t(h[int(k)]), ring_[x].im[r] = uint16_t(h[int(k) + 4]);
        if (r < REACH) ring_[x].re[RING + r] = ring_[x].re[r], ring_[x].im[RING + r] = ring_[x].im[r];
      }
    }
  }
  if (!follows) g.have_from = from;
  g.have_to = to;
  return true;
}

// The symbols to transform: those whose samples are in once the band has `until` of them, from sym_t_ on.
void FrontEnd::gpu_expect(uint64_t until) {
  Gpu &g = *gpu_;
  g.spec.clear(), g.begins.clear(), g.phases.clear(), g.next = 0, g.cfo = cfo_;
  int extras = 0;
  double phase = nco_phase_, at = nco_at_, start = sym_t_;
  for (uint64_t n = sym_in_; g.spec.size() < size_t(cuda::Symbols::kMost); n++, start += T + drift_) {
    const double w = start + CP - BACK;
    if (double(until) < w + N + 1) break;
    const double i = std::floor(w);
    phase = wrap(phase + 2 * M_PI * cfo_ * (i - at) / fs_), at = i;
    const bool extra = n < 64 || n % 8 == 0 || (ants_ == 2 && n % 4 == 0);  // (what gpu_track asks of it)
    g.spec.push_back({uint32_t(uint64_t(i) & (RING - 1)), float(-phase), extra ? extras++ : -1});
    g.begins.push_back(uint64_t(i)), g.phases.push_back(phase);
  }
}

// track(), of the symbols the GPU transformed. False: the GPU failed.
bool FrontEnd::gpu_track(const FrameFn &on_frame) {
  Gpu &g = *gpu_;
  while (locked_) {
    const double w = sym_t_ + CP - BACK;
    if (double(ny_) < w + N + 1) break;
    // none left, or not where the symbols turned out to be (a new lock, a move), or by a carrier 600 Hz off, a 44th of
    // their spacing (28 dB under the signal): transformed again from here on. (After a jump the carrier loop swings by 200 to
    // 400 Hz and back within some 50 symbols: at a closer limit a batch went back to the GPU up to ten times.)
    if (g.next >= g.spec.size() || std::abs(w - double(g.begins[g.next])) > 3 || std::abs(cfo_ - g.cfo) > 600) {
      if (!gpu_cells(on_frame)) return false;
      if (++g.trips > 3 && g.idle > 10) {
        unlock();
        return true;
      }
      gpu_expect(ny_);
      int extras = 0;
      for (const cuda::Spec &s : g.spec) extras += s.extra >= 0;
      if (g.spec.empty() || !g.dev.transform(g.spec, extras, float(-2 * M_PI * g.cfo / fs_))) return false;
    }
    const size_t at = g.next;
    const cuda::Seen &seen = g.dev.seen()[at];
    const double i = double(g.begins[at]);
    nco_phase_ = wrap(nco_phase_ + 2 * M_PI * cfo_ * (i - nco_at_) / fs_), nco_at_ = i;
    // the carrier as it is known now against what the GPU took off, in the middle of the symbol
    const double off = wrap(nco_phase_ - g.phases[at] + 2 * M_PI * (cfo_ - g.cfo) * (N / 2) / fs_);
    const double wph = 2 * M_PI * (w - i - BACK) / N;
    const cf turned = std::polar(1.0f, float(-off));

    float zr[24] = {}, zi[24] = {};
    cf now_at[2][24];
    for (int x = 0; x < ants_; x++)
      for (int p = 0; p < 24; p++) {
        now_at[x][p] = cf(seen.pilot[x][p][0], seen.pilot[x][p][1]) * turned;
        if (!have_ref_) pref_[x][size_t(p)] = now_at[x][p] * std::polar(1.0f, float(wph * (LAY.pil[p] - N / 2)));
        const cf z = now_at[x][p] * std::conj(pref_[x][size_t(p)]);
        zr[p] += z.real(), zi[p] += z.imag();
      }
    if (!have_ref_) have_ref_ = true, slope_ = 0;
    const PilotFit fit = fit_pilots(zr, zi, float(wph), slope_);
    const double c = fit.phase, slope = fit.slope;
    const bool good = fit.coherence >= 0.5f, was_good = bad_ == 0;
    bad_ = good ? 0 : bad_ + 1;
    const uint32_t asks = prefix_asks_;
    const bool pilots_ask = bad_ >= 8 && bad_ % 64 == 8, eq_asks = asks != asks_seen_ && sym_in_ >= 8;
    asks_seen_ = asks;
    if (pilots_ask || eq_asks) {
      int move;
      if (!gpu_samples(uint64_t(sym_t_) - 8 * T, ny_)) return false;  // (all there are: asked once, it is often asked again)
      if (prefix_move(move)) {
        if (std::abs(move) > (pilots_ask ? 8 : CP)) {
          if (!gpu_cells(on_frame)) return false;
          g.spec.clear(), g.next = 0;
          if (move_window(move)) continue;
          unlock();
          return true;
        }
        if (pilots_ask) have_ref_ = false;
      }
    }
    if (bad_ >= HOLD) {
      if (!gpu_cells(on_frame)) return false;
      unlock();
      return true;
    }
    g.next++;
    // the band: the window's ramp and the pilots' phase and slope, and the carrier's own, in one turn
    const double B = wph - slope, A = -wph * (N / 2) - c + slope * table_bin(0) - off;
    Gpu::Came in{};
    in.sym = sym_in_, in.slot = int(g.n_bands++ % cuda::Symbols::kBands), in.equalized = in.window = -1;
    g.bands.push_back({int(at), in.slot, float(wrap(A + B * B0)), float(B)});
    if (good)
      for (int x = 0; x < ants_; x++)
        for (int p = 0; p < 24; p++) {
          const cf e = now_at[x][p] * std::polar(1.0f, float(wrap(A + off + B * LAY.pil[p])));
          pref_[x][size_t(p)] += (e - pref_[x][size_t(p)]) * (1.0f / 64);
        }
    const bool placeholders = lost_.among(sym_t_ + N / 16, sym_t_ + N - N / 16);
    in.dc = float(-carrier_hz() / sp_);
    float over_noise = 0;
    for (int x = 0; x < ants_; x++) {
      float pw = 0;
      int quiet = 0;
      for (int h = 0; h < LAY.n_hole; h++)
        if (tells_noise(LAY.hole[h], in.dc)) pw += seen.hole[x][h], quiet++;
      pw /= float(quiet);
      noise_[x] = noise_[x] < 0 ? pw : noise_[x] + (pw - noise_[x]) * (1.0f / 64);
      in.noise[x] = noise_[x];
      const float p = seen.power[x];
      const bool heard = !placeholders && (p > kHeard * EqIn::NB * noise_[x] || p > kFallen * level_[x]);
      if (heard) level_[x] = level_[x] > 0 ? level_[x] + (p - level_[x]) * (1.0f / 64) : p;
      in.heard |= uint8_t(heard) << x, in.power += p;
      over_noise += p / (EqIn::NB * noise_[x] + 1e-30f);
    }
    const int ex = g.spec[at].extra;
    const cuda::Extra *const extra = ex >= 0 ? g.dev.extra() + ex : nullptr;
    if (ants_ == 2 && sym_in_ % 4 == 0 && extra && !placeholders && over_noise < SharedNoise::kClear)
      shared_.symbol(reinterpret_cast<const cf *>(extra->empty[0]), reinterpret_cast<const cf *>(extra->empty[1]), in.dc);
    in.shared = shared_.now();

    if (sym_in_ > 0 && good && was_good) cfo_ += KF * wrap(c - last_c_ - 2 * M_PI * (w - last_w_) / N) / (2 * M_PI) * fs_ / T;
    if (good) last_c_ = c, last_w_ = w;
    const double delta = good ? slope * N / (2 * M_PI) : 0;
    drift_ -= KI * delta;
    sym_t_ += T + drift_ - KP * delta;
    if (good) slope_ = float((1 - KP) * slope);
    // the pilot cycle's phase (track())
    const bool ask = extra && (sym_in_ < 64 || sym_in_ % 8 == 0);
    if (good && ask) {
      int meas = 0;
      float best = -1;
      for (int b = 0; b < 4; b++) {
        float pw[28];
        for (int n = 0; n < 28; n++) pw[n] = extra->comb[0][b + 4 * n] + (ants_ == 2 ? extra->comb[1][b + 4 * n] : 0);
        std::nth_element(pw, pw + 13, pw + 28);
        const float med = pw[13] + *std::min_element(pw + 14, pw + 28);
        if (med > best) best = med, meas = b;
      }
      const int offset = int((meas + sym_in_) % 4);
      for (int o = 0; o < 4; o++) ph_votes_[o] = ph_votes_[o] * 0.98f + (o == offset);
    }
    const int best_off = int(std::max_element(ph_votes_, ph_votes_ + 4) - ph_votes_);
    in.ph = uint8_t(((best_off - int(sym_in_ % 4)) % 4 + 4) % 4);
    g.came.push_back(in);
    sym_in_++;
    const uint64_t out = sym_in_ > uint64_t(kLook) ? sym_in_ - kLook : 0;
    if (const uint64_t f = frames_; f != seen_frames_) seen_frames_ = f, last_frame_sym_ = out ? out - 1 : 0;
    if (out > last_frame_sym_ + NO_FRAME) {
      if (!gpu_cells(on_frame)) return false;
      unlock();
      return true;
    }
  }
  return gpu_cells(on_frame);
}

// equalize_in, of the symbols tracked since the last time. False: the GPU failed.
bool FrontEnd::gpu_cells(const FrameFn &on_frame) {
  Gpu &g = *gpu_;
  if (g.came.empty()) return true;
  g.windows.clear(), g.symbols.clear();
  for (Gpu::Came &c : g.came) {
    g.kept[c.sym % kWindow] = {true, c.sym, c.slot, c.ph, c.heard};
    if (c.sym < uint64_t(kLook)) continue;
    const uint64_t s = c.sym - kLook;
    const Gpu::Kept &then = g.kept[s % kWindow];
    if (!then.any || then.sym != s) continue;
    if (s >= gains_to_) {  // work_out_gains
      gains_to_ = s + kGainSymbols;
      cuda::Window w{};
      int count[2][4] = {};
      for (int i = 0; i < kWindow; i++) {
        const Gpu::Kept &k = g.kept[i];
        const bool in = k.any && k.sym + kWindow > c.sym;
        w.slot[i] = in ? k.slot : -1, w.ph[i] = k.ph, w.heard[i] = in ? k.heard : 0;
        for (int x = 0; x < ants_; x++) count[x][k.ph] += w.heard[i] >> x & 1;
      }
      bool any = false;  // (an antenna whose channel is known: channel_from)
      for (int x = 0; x < ants_; x++) any |= (count[x][0] || count[x][2]) && (count[x][1] || count[x][3]);
      if (any) {
        w.to = g.gain = int(g.n_gains++ % cuda::Symbols::kGains);
        w.dc = c.dc, w.noise[0] = c.noise[0], w.noise[1] = c.noise[1];
        w.mid[0] = c.shared.mid.real(), w.mid[1] = c.shared.mid.imag();
        w.slope[0] = c.shared.slope.real(), w.slope[1] = c.shared.slope.imag(), w.turn = c.shared.turn;
        c.window = int(g.windows.size());
        g.windows.push_back(w);
      } else {
        c.window = -2;  // (no signal: its power counts as 0)
      }
    }
    c.equalized = int(g.symbols.size()), c.heard_then = then.heard;
    g.symbols.push_back({then.slot, g.gain, then.ph});
  }
  const bool ok = g.dev.cells(g.bands, g.windows, g.symbols, doubt_, g.measures);
  g.bands.clear(), g.measures.clear();
  if (!ok) return false;
  for (const Gpu::Came &c : g.came) {
    kinds_.came(c.sym, c.power);
    if (c.equalized < 0) continue;
    if (c.window != -1)
      for (int x = 0; x < ants_; x++) {
        const float p = c.window >= 0 ? g.dev.power()[2 * c.window + x] : 0, m = signal_[x];
        signal_[x] = m <= 0 ? p : m + (p - m) * (1.0f / 64);
      }
    const uint64_t s = c.sym - kLook;
    g.symbol = c.equalized, g.told = g.dev.told() + c.equalized, g.cells = g.dev.cells_of(size_t(c.equalized));
    const cuda::Told &t = *g.told;
    dl_.push(reinterpret_cast<const cf *>(t.link));
    const SymbolKinds::Shares shares{t.inner, t.axes};
    const Equalized e{t.err, shares, SymbolKinds::plain_picture(shares) ? Sequence::None : sequence_by(t.fill, t.sync)};
    count_unread(s, e.shares);
    g.in.kind = EqIn::Symbol, g.in.sym = s, g.in.ph = uint8_t(g.symbols[size_t(c.equalized)].ph);
    g.in.heard = c.heard_then;
    deliver(frame_symbol(g.in, e), on_frame);
  }
  g.told = nullptr, g.cells = nullptr;
  g.came.clear();
  return true;
}

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Read one PC5 session from stdin and correlate GPU lifetimes with CPU paging."""
import sys


def fields(line):
    return dict(x.split("=", 1) for x in line.split() if "=" in x)


def report(stream):
    records = {}
    identity = None
    for line in stream:
        if line.startswith("PW_REPORT/"):
            key = fields(line)
            session = (key.get("pid"), key.get("time"), key.get("profile"), key.get("cycle"))
            if identity is not None and session != identity:
                raise ValueError("Несколько сеансов в одном отчёте")
            identity = session
        if not line.startswith("REC seq="):
            continue
        text = line.rstrip()
        parts = text.split(None, 3)
        if len(parts) < 4 or not parts[2].startswith("t="):
            continue
        try:
            no, t = int(parts[1][4:]), float(parts[2][2:])
        except ValueError:
            continue
        if no in records and records[no] != (t, parts[3]):
            raise ValueError(f"Конфликт записей seq={no}")
        records[no] = t, parts[3]
    live = {}
    out = []
    failures = []
    hud = []
    waits = {}
    recovery = {}
    last_pulse = None
    last_private = None
    last_files = None
    slow = []
    gaps = 0
    previous = 0
    for no, (t, line) in sorted(records.items()):
        if no > previous + 1:
            gaps += no - previous - 1
        previous = no
        try:
            if "PC5 memory kind=" in line:
                row = fields(line.split("PC5 memory ", 1)[1])
                kind, size, ident = row["kind"], int(row["bytes"]), row["memory"]
                status = int(row["status"], 0)
                if kind == "free":
                    live.pop(ident, None)
                elif kind == "alloc" and not status and int(ident, 16):
                    live[ident] = size
                elif kind.startswith("committed_"):
                    # The allocation and resource describe the same physical bytes.
                    others = [n for h, n in live.items() if h != ident]
                    out.append(f"{t:.3f} {kind} {size / 2**20:g} МиБ, код {status & 0xffffffff:#x}, "
                               f"крупнейшее другое выделение в журнале {max(others, default=0) / 2**20:g} МиБ")
                    if status:
                        failures.append(t)
            elif "pw_pc5_hud: second " in line:
                row = fields(line)
                n, ns = int(row["presented"]), int(row["elapsed_ns"])
                if ns > 0 and n >= 0:
                    hud.append((t, n, ns))
                    if n * 1000000000 < 12 * ns:
                        slow.append((t, n, ns, int(row.get("gpu", "-1"))))
            elif "wine-ps5: private saved=" in line:
                row = fields(line)
                saved, restored = int(row["saved"]), int(row["restored"])
                if last_private and saved >= last_private[0] and restored >= last_private[1]:
                    writes, reads = saved - last_private[0], restored - last_private[1]
                    if writes >= 256 and reads * 4 >= writes * 3:
                        out.append(f"{t:.3f} за {t-last_private[2]:.2f} с выгружено {writes} страниц, "
                                   f"восстановлено {reads} (накопленные события разных страниц)")
                last_private = saved, restored, t
                out.append(f"{t:.3f} выгружено {int(row['saved']) / 64:g} МиБ, "
                           f"возвращено {int(row['restored']) / 64:g} МиБ, "
                           f"SSD запись {int(row['disk_out']) / 64:g} МиБ, "
                           f"чтение {int(row['disk_in']) / 64:g} МиБ, ошибки {int(row['errors'])}")
                if "pread_calls" in row:
                    out.append(f"{t:.3f} фактических pread {int(row['pread_calls'])}, "
                               f"прочитано {int(row['pread_kib']) / 1024:g} МиБ, "
                               f"попаданий в окно чтения {int(row['window_hits'])}")
            elif "PC5 file cache views=" in line:
                row = fields(line)
                reads, repeats = int(row["reads"]), int(row["refaults"])
                if last_files:
                    delta = reads - last_files[0]
                    again = repeats - last_files[1]
                    if delta >= 32 and 2 * again > delta:
                        out.append(f"{t:.3f} файловый кэш {int(row['resident_kib']) / 1024:g} МиБ, "
                                   f"повторных чтений {again} из {delta}")
                last_files = reads, repeats
            elif "UMA pulse " in line:
                row = fields(line)
                saved = int(row["saved_kib"])
                if last_pulse and saved >= last_pulse[1] and t > last_pulse[0]:
                    rate = (saved - last_pulse[1]) / 1024 / (t - last_pulse[0])
                    out.append(f"{t:.3f} опережающая выгрузка {rate:.2f} МиБ/с, "
                               f"максимум {int(row['worst_us']) / 1000:g} мс за проход")
                else:
                    out.append(f"{t:.3f} {line}")
                last_pulse = t, saved
                if "hot_hints" in row:
                    out.append(f"{t:.3f} записей очереди восстановления {int(row['hot_hints'])}, "
                               f"срочных повторных выгрузок {int(row['hot_out'])}")
            elif "UMA request_kib=" in line:
                row = fields(line)
                request = int(row["request_kib"])
                count, saved = recovery.get(request, (0, 0))
                recovery[request] = count + 1, saved + int(row["saved_kib"])
                out.append(f"{t:.3f} {line}")
            elif "wait timed out in thread " in line and "blocked by " in line:
                target = line.split("blocked by ", 1)[1].split(",")[0].split()[0]
                waiter = line.split("wait timed out in thread ", 1)[1].split(",")[0]
                section = line.split(" section ", 1)[-1].split()[0]
                waits.setdefault((target, section), set()).add(waiter)
            elif any(x in line for x in ("split refused bytes=", "private stage=",
                                         "direct memory free=", "loading done by=", "session_end ")):
                out.append(f"{t:.3f} {line}")
        except (KeyError, ValueError, IndexError):
            out.append(f"Неполная запись seq={no}")
    for req, (count, saved) in recovery.items():
        out.append(f"Запросы {req / 1024:g} МиБ, проходов {count}, суммарно выгружено {saved / 1024:g} МиБ")
    for (target, section), waiters in waits.items():
        out.append(f"Секция {section}, владелец {target}, тайм-ауты у {len(waiters)} разных потоков")
    for t in failures:
        following = [(sec, n, ns) for sec, n, ns in hud if sec - ns / 1e9 >= t]
        zero = sum(not n for _, n, _ in following)
        frames = sum(n for _, n, _ in following)
        out.append(f"После отказа t={t:.3f} в полных интервалах HUD получено {frames} кадров, "
                   f"нулевых отчётов {zero} из {len(following)}")
    if slow:
        ns = sum(d for _, _, d, _ in slow)
        frames = sum(n for _, n, _, _ in slow)
        busy = [(d, gpu) for _, _, d, gpu in slow if 0 <= gpu <= 100]
        gpu = (f"{sum(d * g for d, g in busy) / sum(d for d, _ in busy):.1f}%" if busy else "нет данных")
        out.append(f"Ниже 12 FPS в {len(slow)} интервалах HUD, {frames} кадров за "
                   f"{ns / 1e9:.3f} с, загрузка GPU {gpu}")
    out.append(f"Записей {len(records)}, пропущено номеров {gaps}, отчётов HUD {len(hud)}")
    return out


if __name__ == "__main__":
    print("\n".join(report(sys.stdin)))

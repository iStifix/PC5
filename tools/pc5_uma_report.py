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
            elif "wine-ps5: private saved=" in line:
                row = fields(line)
                out.append(f"{t:.3f} выгружено {int(row['saved']) / 64:g} МиБ, "
                           f"возвращено {int(row['restored']) / 64:g} МиБ, "
                           f"SSD запись {int(row['disk_out']) / 64:g} МиБ, "
                           f"чтение {int(row['disk_in']) / 64:g} МиБ, ошибки {int(row['errors'])}")
            elif any(x in line for x in ("UMA request_kib=", "split refused bytes=", "private stage=",
                                         "direct memory free=", "loading done by=", "session_end ")):
                out.append(f"{t:.3f} {line}")
        except (KeyError, ValueError):
            out.append(f"Неполная запись seq={no}")
    for t in failures:
        following = [(sec, n, ns) for sec, n, ns in hud if sec - ns / 1e9 >= t]
        zero = sum(not n for _, n, _ in following)
        frames = sum(n for _, n, _ in following)
        out.append(f"После отказа t={t:.3f} в полных интервалах HUD получено {frames} кадров, "
                   f"нулевых отчётов {zero} из {len(following)}")
    out.append(f"Записей {len(records)}, пропущено номеров {gaps}, отчётов HUD {len(hud)}")
    return out


if __name__ == "__main__":
    print("\n".join(report(sys.stdin)))

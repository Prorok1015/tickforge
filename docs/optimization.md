# Offline parameter search

A strategy without absolute prices, such as `mean_reversion`, still has parameters:
how long its window is, how deep a dip must be, how much profit it waits for.
`optimize` tries a grid of values on recorded sessions and chooses one, honestly:
the choice is made on training sessions only and checked on test sessions it never
saw. It runs nothing live and sends no orders.

```sh
./build/tickforge optimize --config examples/mean-reversion.toml \
    --search examples/search-mean-reversion.toml \
    --train recordings/hour-1.csv --train recordings/hour-2.csv --train recordings/hour-3.csv \
    --test recordings/hour-4.csv --test recordings/hour-5.csv \
    --threads 8 --report reports/search
```

| Flag | Meaning |
| --- | --- |
| `--config` | the base config; every candidate starts from it |
| `--search` | what to vary and how to choose (below) |
| `--train` (repeatable, required) | sessions the choice is made on |
| `--test` (repeatable) | sessions only the leading candidates are run on, after the choice |
| `--set KEY=VALUE` (repeatable) | applied to every candidate before its own values |
| `--threads N` | parallel runs, 1..256; default one per hardware thread |
| `--report PREFIX` | writes `PREFIX-candidates.csv` and `PREFIX-best.toml` (new files only) |

## The search file

```toml
version = 1

[search]
min_round_trips = 10    # default 1
selection = "plateau"   # or "best"; default "plateau"
show = 10               # default 10

[[parameter]]           # one table per searched key: a grid axis
key = "strategy.entry_below"
values = ["0.05%", "0.10%", "0.15%"]
```

Each candidate is one combination of values, applied to the base config exactly like
`--set`, so the search works for any strategy and any config key without knowing what
it means — including individual slots in a multi-strategy portfolio via
`strategies.<id>.<key>` (see `examples/multi-strategy.toml` and
`examples/search-multi-strategy.toml`). The grid is the product of all axes (at most
100000 candidates); every candidate is validated before the first run. Values are
strings, as in configs.

## How a candidate is judged

Each candidate runs on every training session through the same engine as `strategy`
and `live` (simulated execution, the same fees, latency, and risk limits). Per run:

- **PnL**: realized plus unrealized at the last trusted bid, in USDT;
- **round trips**: sell orders that ended with a fill;
- **max drawdown**: the deepest fall of equity (marked at the bid) below its earlier
  peak within the run; across sessions the worst run counts;
- **fees** paid.

Then the candidates are ranked, using the training sessions only:

1. **Eligible first.** A candidate with fewer than `min_round_trips` closed trades on
   the training sessions is not eligible. One lucky trade proves nothing, and a
   candidate that never trades would otherwise beat every candidate that loses a
   little: "do nothing" is not a strategy.
2. **Score.** With `selection = "best"` it is the training PnL. With `"plateau"` it is
   the average of the candidate's PnL and that of its grid neighbours (one parameter
   one step away). A value whose neighbours also work describes the market; a lone
   spike surrounded by losses is usually noise fitted to these sessions.
3. Ties keep grid order, so a search is reproducible. The thread count never changes
   the results.

## Train and test

The more candidates a search tries, the better its best training result looks, and the
less that result means: among hundreds of combinations some fit the noise of the
training hours by chance. Only sessions that took no part in the choice can tell
whether a choice works. So:

- the choice (rank 1) is fixed from training results before any test session runs;
- only the `show` leading candidates are then run on the test sessions, and their test
  columns are printed next to the training ones;
- a large gap between training and test results means the parameters were fitted to
  noise.

Test sessions are a control group. Searching again after looking at test results, and
again, quietly turns them into training data; a new choice then needs new sessions it
has never seen.

## Output

The console prints the leading candidates:

```text
rank      score   train PnL trips   max DD    test PnL trips   max DD  parameters
   1    +0.0018     +0.0018     1   0.0000     +0.0018     1   0.0000  strategy.entry_below=1% strategy.take_profit=1%
```

`PREFIX-candidates.csv` lists every candidate in rank order with its values, score,
and training totals in atoms; test totals are filled only for the candidates that
were tested. `PREFIX-best.toml` is the base config with the chosen values applied,
ready for `strategy` or `live`. Its header comments record the values and the training
and test results; comments of the base file are not kept. Nothing is written as
chosen when no candidate is eligible. Once chosen, check how sensitive the config is
to fees and latency on held-out sessions with [`tickforge compare`](comparison.md).

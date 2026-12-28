# AAPL holding in the paper account — verified, and the proposed external baseline

Read-only verification 2026-12-28 ~19:10 UTC (fresh snapshot via paper_baseline preview and
mnq_runner, client ids 94/97, port 4002):

- account DUR3****2 (fingerprint be5b3411f0c41ad6), cash 1,001,978.60 USD, 0 open orders
- position: **+1 AAPL**, con_id **265598**, STK NASDAQ, multiplier 1, mark 344.47 USD (delayed)

An earlier baseline approved by the operator on 2026-11-30 exists at
`~/.local/share/algotrader/external-baselines/be5b3411f0c4.baseline` (1 AAPL share, mark 358.54
from a close on 2026-11-27). It is **stale** (14-day approval age, 7-day mark age) and it names
AAPL as ticker 1, which in the MNQ trial catalogue is MNQ. It cannot be used as is.

## Proposal (not approved, not active)

The MNQ trial catalogue (`research/mnq-paper-trial/catalogue.csv`) maps MNQ to ticker 1 and
AAPL to ticker 2 so one run can see both. A preview against that catalogue wrote:

`results/paper-baseline/proposal-be5b3411-1798485201.txt`

  holding|2|AAPL|STK|NASDAQ|USD|1|1|344.4|1798485201|quote|1798485201|265598

The proposal has `created 0` and is refused by `load_baseline()` ("baseline has no approval
timestamp") and by mnq_runner ("REFUSED ... an unapproved or stale proposal is not usable").

## To approve (operator action, no orders involved)

    ./build/ibkr/paper_baseline --account DUR336102 --approve \
      --from results/paper-baseline/proposal-be5b3411-1798485201.txt \
      --note "1 AAPL share is a manual holding, not strategy inventory" --confirm-account DUR336102

Then run the read-only check:

    ./build/ibkr/mnq_runner --config configs/mnq-paper-trial.conf --journal <scratch> \
      --account DUR336102 --session 2026-12-28 --instruments research/mnq-paper-trial/catalogue.csv \
      --port 4002 --client-id 97 --baseline ~/.local/share/algotrader/external-baselines/be5b3411f0c4.baseline

## Behaviour after approval

Reconciliation compares broker positions to managed + approved external, contract by contract
(con_id, multiplier, currency). +1 AAPL reconciles; +2 or 0 AAPL, a different contract, or any
new position halts the engine and the runner (tests: `test_runner_halts_when_the_external_holding_changes`,
`test_external_quantity_changed`, `test_external_holding_disappeared`). The baseline only widens
account exposure; it is never traded, closed or offset by the engine.

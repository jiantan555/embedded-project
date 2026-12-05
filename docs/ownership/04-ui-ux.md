# 04 — UI/UX & Dashboard Developer

**Owner:** sirwichykay-beep  **GitHub:** `sirwichykay-beep`  **Committed:** _fill date_
You own the owner dashboard, the courier phone terminal, the camera page and
the wording of every alert. You do not own the firmware, but you must know what
the screen shows and why.

## In my own words (5–8 sentences, write this yourself)

_TODO: who uses each screen, what they need, and what the screen must never show._

## What I own

- `frontend/` — Next.js owner dashboard (`app/ui/*`, Thai copy, states)
- `web/` — courier phone terminal (`index.html`, `app.js`, `style.css`)
- `frontend/public/camera.js` — MediaPipe face verdict page
- Alert wording (Telegram), error states, empty states
- The no-LCD demo path (phone terminal instead of the box display)

## What I must be able to point at

- `frontend/public/camera.js` — the detector, confidence and per-frame verdict
- `web/app.js` — PIN entry, masked display, `/api/v1/unlock-request`
- `frontend/app/ui/Dashboard.tsx` — login, status, events, stats
- `server/index.mjs` — the admin endpoints the dashboard calls
- The face freshness window (`FACE_FRESH_S`) and what the UI says when it lapses

## Questions I will be asked (prepare a 30-second answer each)

1. Demo the courier flow from the phone, screen by screen.
2. How does the camera page decide "face present"? Model, confidence, rate.
3. What happens on no face or a stale verdict — on screen and in the firmware?
4. What does the dashboard show, and how often does it refresh?
5. Why can the owner never see the PIN?
6. Where do alerts go, what do they say, and what is deliberately left out?
7. Walk the no-LCD flow: terminal URL, `relay_api`, camera page.
8. What is the fallback if the camera page fails during the demo?
9. What UX choices did you make for Thai users and error recovery?
10. How do you know the dashboard is showing live data, not a cached screen?

## Verification I ran (paste the command and the output)

- [ ] Dashboard login → online state → issue PIN button
- [ ] Phone terminal: 6 digits, masked, submit, success and failure states
- [ ] Camera page: face present / absent / camera blocked
- [ ] Screenshot of each state (dashboard, terminal, camera)
- [ ] No PIN appears anywhere in the dashboard DOM or network responses

## If it breaks in the demo, I say

_TODO: use the fake board for the dashboard, keep the camera page warm, show
the recorded video segment._

## Commit checklist

- [ ] name + GitHub handle at the top
- [ ] answers in my own words
- [ ] screenshots or state output pasted
- [ ] only this file staged (`git add docs/ownership/04-ui-ux.md`)

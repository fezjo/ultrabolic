Always read README.md. Don't edit it unless approved.
Keep relevant TDOO files up to date. Only add stuff to them, so we know what the past issues were. Keep them concise.

If given a big review task, use subagents.
Almost always, there are other agents working in the repo. They will be changing files, adding tests, breaking tests. Keep this in mind, including not running `git stash` - it will confuse everyone.
Don't write tests that restate a constant, table, or literal from the code or docs — if the value changes you just edit both. Test behaviour, and before adding a test name the bug it catches that nothing else does; if you can't, skip it.
If you are going in circles, not being able to understand what you should be doing, because it is not clear or it is contradictory, stop and ask for clarification.
Note that there is a limit of 30 images per conversation, you have to use subagents when you want to analyze lot of images (Upstream request failed: [invalid_request_error] Too many images in request: 31 > 30)
Before finishing the task, check tests and linter.
Before really finishing the task and commiting/rebasing into master, you have to run an independent review subagent.
If review found mistakes, before fixing them, try to make a reproduction test. It may not be necessary to keep the test, but the issue should be confirmed before fixing it. Afterward, decide if the test should be kept or not.
Use `mise` for running tasks and `uv`, `ruff` and `ty` for Python.

Don't talk too much. Extremely long and convoluted sentences and paragraphs are not helpful. Collect your thoughts and only communicate with me in simple and understandable manner.
Before you try something out or launch an experiment, write a short single or few sentence simple explanation of what you are going to do, why and what do you expect to happen. I don't want to see walls of running shells, small test scripts and code changes with no actual explanation at the top. I want to keep check on your process.
Feel free to add tests to confirm your changes change behavior. But ALWAYS think if the tests should remain in the testsuite permanently. Are they really testing a crucial core behavior or a nasty corner case? Are they testing a behavior that is likely to be changed by mistake or by unrelated changes?
Default to not writing comments. Don't write stories or reference documentation. Don't explain what the code does. These types of comments get out of date and become confusing.
Docs and code state only the current truth. Never write retractions, "an earlier note said X", changelogs, or commentary about past edits. To correct something, replace the text with the correct statement; do not narrate the old one.

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { selectVersion, findRelease, findRunTag, archiveNames, prepare, publish } = require('./release.cjs');

const tag = (name, sha = 'previous') => ({ name, commit: { sha } });

test('first release uses the manifest version, even for a manual major request', () => {
    assert.equal(selectVersion([], 'current', 'patch', '0.1.0'), '0.1.0');
    assert.equal(selectVersion([], 'current', 'major', '0.1.0'), '0.1.0');
});

test('patch is based on numeric semver order, ignoring unrelated and prerelease tags', () => {
    assert.equal(selectVersion([
        tag('v0.9.9'), tag('v0.10.2'), tag('v0.10.1'), tag('v2.0.0-rc.1'),
        tag('v01.0.0'), tag('backup'), tag('99.0.0'),
    ], 'current', 'patch', '0.1.0'), '0.10.3');
});

test('minor and major increments reset lower components', () => {
    const tags = [tag('v1.9.12')];
    assert.equal(selectVersion(tags, 'current', 'minor', '0.1.0'), '1.10.0');
    assert.equal(selectVersion(tags, 'current', 'major', '0.1.0'), '2.0.0');
});

test('retrying a tagged commit reuses its version instead of allocating another tag', () => {
    const tags = [tag('v0.1.0'), tag('v0.1.1', 'current')];
    assert.equal(selectVersion(tags, 'current', 'patch', '0.1.0'), '0.1.1');
    assert.equal(selectVersion(tags, 'current', 'major', '0.1.0'), '0.1.1');
});

test('a new manual run can bump an already released commit', () => {
    const tags = [tag('v0.1.1', 'current')];
    assert.equal(selectVersion(tags, 'current', 'minor', '0.1.0', true), '0.2.0');
    assert.equal(selectVersion(tags, 'current', 'major', '0.1.0', true), '1.0.0');
});

test('manual retry finds its annotated tag rather than another run on the same commit', async () => {
    const github = { rest: { git: {
        getRef: async ({ ref }) => ({
            data: { object: { type: 'tag', sha: ref } },
        }),
        getTag: async ({ tag_sha }) => ({
            data: { message: `cmint\nGitHub Actions run: ${tag_sha === 'tags/v0.2.0' ? 42 : 41}\n` },
        }),
    } } };
    const context = { repo: { owner: 'owner', repo: 'repo' }, sha: 'current', runId: 42 };
    assert.equal(await findRunTag(github, context, [
        tag('v0.1.1', 'current'), tag('v0.2.0', 'current'), tag('v0.3.0', 'other'),
    ]), 'v0.2.0');
    assert.equal(await findRunTag(github, { ...context, runId: 43 }, [
        tag('v0.2.0', 'current'),
    ]), null);
});

test('findRelease falls back to listReleases to locate draft releases on 404', async () => {
    const draft = { id: 99, tag_name: 'v1.2.3', draft: true };
    const github = {
        paginate: async (fn) => fn(),
        rest: {
            repos: {
                getReleaseByTag: async () => {
                    const err = new Error('Not Found');
                    err.status = 404;
                    throw err;
                },
                listReleases: async () => [{ id: 1, tag_name: 'v1.2.2', draft: false }, draft],
            },
        },
    };
    const found = await findRelease(github, { owner: 'owner', repo: 'repo' }, 'v1.2.3');
    assert.deepEqual(found, draft);
    const missing = await findRelease(github, { owner: 'owner', repo: 'repo' }, 'v9.9.9');
    assert.equal(missing, null);
});

test('publish reuses an existing draft release and avoids downgrading latest if a newer tag exists', async () => {
    const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'cmint-rel-test-'));
    const origCwd = process.cwd();
    const origVer = process.env.RELEASE_VERSION;
    const origTag = process.env.RELEASE_TAG;
    try {
        const dist = path.join(tmp, 'dist');
        fs.mkdirSync(dist);
        for (const name of archiveNames('1.2.3')) {
            fs.writeFileSync(path.join(dist, name), `payload-${name}`);
        }
        process.chdir(tmp);
        process.env.RELEASE_VERSION = '1.2.3';
        process.env.RELEASE_TAG = 'v1.2.3';

        let createCalled = false;
        let updatedPayload = null;
        const uploadedAssets = [];
        const github = {
            paginate: async (fn, params) => fn(params),
            rest: {
                git: {
                    getRef: async () => ({ data: { object: { sha: 'tag-sha' } } }),
                },
                repos: {
                    getCommit: async () => ({ data: { sha: 'sha-123' } }),
                    getReleaseByTag: async () => {
                        const err = new Error('Not Found');
                        err.status = 404;
                        throw err;
                    },
                    listReleases: async () => [{ id: 777, tag_name: 'v1.2.3', draft: true }],
                    createRelease: async () => {
                        createCalled = true;
                        return { data: { id: 888, draft: true } };
                    },
                    listReleaseAssets: async () => uploadedAssets,
                    deleteReleaseAsset: async () => {},
                    uploadReleaseAsset: async ({ name, data }) => {
                        uploadedAssets.push({ id: uploadedAssets.length + 1, name, state: 'uploaded', size: data.length });
                    },
                    listTags: async () => [tag('v1.2.3', 'sha-123'), tag('v1.3.0', 'newer-sha')],
                    updateRelease: async (payload) => {
                        updatedPayload = payload;
                        return { data: { html_url: 'https://example.invalid/releases/v1.2.3' } };
                    },
                },
            },
        };
        const summary = {
            addHeading() { return this; },
            addLink() { return this; },
            async write() {},
        };
        const core = { info() {}, summary };
        const context = {
            eventName: 'workflow_dispatch',
            ref: 'refs/heads/main',
            sha: 'sha-123',
            runId: 55,
            repo: { owner: 'owner', repo: 'repo' },
        };
        await publish({ github, context, core });
        assert.equal(createCalled, false, 'publish should reuse existing draft release');
        assert.equal(updatedPayload.release_id, 777);
        assert.equal(updatedPayload.draft, false);
        assert.equal(updatedPayload.make_latest, 'false');
    } finally {
        process.chdir(origCwd);
        if (origVer === undefined) delete process.env.RELEASE_VERSION;
        else process.env.RELEASE_VERSION = origVer;
        if (origTag === undefined) delete process.env.RELEASE_TAG;
        else process.env.RELEASE_TAG = origTag;
        fs.rmSync(tmp, { recursive: true, force: true });
    }
});

test('invalid increments and malformed base versions fail explicitly', () => {
    assert.throws(() => selectVersion([], 'current', 'auto', '0.1.0'), /Invalid version increment/);
    assert.throws(() => selectVersion([], 'current', 'patch', 'v0.1.0'), /Invalid release version/);
});

test('push events cannot plan or publish a release', async () => {
    const outputs = {};
    const summary = {
        addHeading() { return this; },
        addRaw() { return this; },
        async write() {},
    };
    const context = { eventName: 'push', ref: 'refs/heads/main', sha: 'current' };
    const core = { setOutput: (key, value) => { outputs[key] = value; }, summary };
    const args = { github: {}, context, core };
    await prepare(args);
    assert.equal(outputs.publish, 'false');
    assert.equal(outputs.tag, '');
    await assert.rejects(publish(args), /Only manual runs on main may publish releases/);
});

test('publish does not create an orphan tag if asset upload fails, and creates tag once upload succeeds', async () => {
    const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'cmint-rel-orphan-'));
    const origCwd = process.cwd();
    const origVer = process.env.RELEASE_VERSION;
    const origTag = process.env.RELEASE_TAG;
    try {
        const dist = path.join(tmp, 'dist');
        fs.mkdirSync(dist);
        for (const name of archiveNames('1.2.4')) {
            fs.writeFileSync(path.join(dist, name), `payload-${name}`);
        }
        process.chdir(tmp);
        process.env.RELEASE_VERSION = '1.2.4';
        process.env.RELEASE_TAG = 'v1.2.4';

        let failUpload = true;
        const callOrder = [];
        const uploadedAssets = [];
        const github = {
            paginate: async (fn, params) => fn(params),
            rest: {
                git: {
                    getRef: async () => {
                        const err = new Error('Not Found');
                        err.status = 404;
                        throw err;
                    },
                    createTag: async () => {
                        callOrder.push('createTag');
                        return { data: { sha: 'tag-obj-sha' } };
                    },
                    createRef: async () => {
                        callOrder.push('createRef');
                    },
                },
                repos: {
                    getReleaseByTag: async () => {
                        const err = new Error('Not Found');
                        err.status = 404;
                        throw err;
                    },
                    listReleases: async () => [],
                    createRelease: async () => {
                        callOrder.push('createRelease');
                        return { data: { id: 901, draft: true } };
                    },
                    listReleaseAssets: async () => uploadedAssets,
                    deleteReleaseAsset: async () => {},
                    uploadReleaseAsset: async ({ name, data }) => {
                        if (failUpload) throw new Error('network upload error');
                        uploadedAssets.push({ id: uploadedAssets.length + 1, name, state: 'uploaded', size: data.length });
                    },
                    listTags: async () => [tag('v1.2.4', 'sha-124')],
                    updateRelease: async (payload) => {
                        callOrder.push('updateRelease');
                        return { data: { html_url: `https://example.invalid/releases/${payload.release_id}` } };
                    },
                },
            },
        };
        const summary = {
            addHeading() { return this; },
            addLink() { return this; },
            async write() {},
        };
        const core = { info() {}, summary };
        const context = {
            eventName: 'workflow_dispatch',
            ref: 'refs/heads/main',
            sha: 'sha-124',
            runId: 77,
            repo: { owner: 'owner', repo: 'repo' },
        };
        await assert.rejects(publish({ github, context, core }), /network upload error/);
        assert.deepEqual(callOrder, ['createRelease']);

        fs.rmSync(path.join(dist, 'SHA256SUMS.txt'), { force: true });
        failUpload = false;
        callOrder.length = 0;
        await publish({ github, context, core });
        assert.deepEqual(callOrder, ['createRelease', 'createTag', 'createRef', 'updateRelease']);
    } finally {
        process.chdir(origCwd);
        if (origVer === undefined) delete process.env.RELEASE_VERSION;
        else process.env.RELEASE_VERSION = origVer;
        if (origTag === undefined) delete process.env.RELEASE_TAG;
        else process.env.RELEASE_TAG = origTag;
        fs.rmSync(tmp, { recursive: true, force: true });
    }
});

test('publish warns when main tip moved since prepare', async () => {
    const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'cmint-release-tip-'));
    const origCwd = process.cwd();
    const origVer = process.env.RELEASE_VERSION;
    const origTag = process.env.RELEASE_TAG;
    try {
        process.chdir(tmp);
        const dist = path.join(tmp, 'dist');
        fs.mkdirSync(dist);
        for (const name of archiveNames('1.2.5')) {
            fs.writeFileSync(path.join(dist, name), `payload-${name}`);
        }
        process.env.RELEASE_VERSION = '1.2.5';
        process.env.RELEASE_TAG = 'v1.2.5';

        const uploadedAssets = [];
        const warnings = [];
        const github = {
            paginate: async (fn, params) => fn(params),
            rest: {
                git: {
                    getRef: async () => {
                        const err = new Error('Not Found');
                        err.status = 404;
                        throw err;
                    },
                    createTag: async () => ({ data: { sha: 'tag-obj-sha' } }),
                    createRef: async () => ({}),
                },
                repos: {
                    getReleaseByTag: async () => {
                        const err = new Error('Not Found');
                        err.status = 404;
                        throw err;
                    },
                    listReleases: async () => [],
                    createRelease: async () => ({ data: { id: 99, draft: true } }),
                    listReleaseAssets: async () => uploadedAssets,
                    deleteReleaseAsset: async () => {},
                    uploadReleaseAsset: async ({ name, data }) => {
                        uploadedAssets.push({ id: uploadedAssets.length + 1, name, state: 'uploaded', size: data.length });
                    },
                    getBranch: async () => ({ data: { commit: { sha: 'newer-main-sha' } } }),
                    listTags: async () => [tag('v1.2.5', 'sha-125')],
                    updateRelease: async (payload) => ({
                        data: { html_url: `https://example.invalid/releases/${payload.release_id}` },
                    }),
                },
            },
        };
        const summary = {
            addHeading() { return this; },
            addLink() { return this; },
            async write() {},
        };
        const core = {
            info() {},
            warning(msg) { warnings.push(msg); },
            summary,
        };
        const context = {
            eventName: 'workflow_dispatch',
            ref: 'refs/heads/main',
            sha: 'sha-125',
            runId: 78,
            repo: { owner: 'owner', repo: 'repo' },
        };

        await publish({ github, context, core });
        assert.equal(warnings.length, 1);
        assert.match(warnings[0], /main has moved since prepare\(\)/i);
    } finally {
        process.chdir(origCwd);
        if (origVer === undefined) delete process.env.RELEASE_VERSION;
        else process.env.RELEASE_VERSION = origVer;
        if (origTag === undefined) delete process.env.RELEASE_TAG;
        else process.env.RELEASE_TAG = origTag;
        fs.rmSync(tmp, { recursive: true, force: true });
    }
});

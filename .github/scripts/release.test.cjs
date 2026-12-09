const test = require('node:test');
const assert = require('node:assert/strict');
const { selectVersion, findRunTag, prepare, publish } = require('./release.cjs');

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

// Body for cy_tools_execute({code: <this file>, input: {}}).
const tracks = await tools.call('tracks.list_tracks', {limit: 10});
const effects = await tools.call('catalog.list_factory_effects', {limit: 2});
return {
    tracks: tracks.tracks.map(track => ({id: track.trackId, name: track.name})),
    effects: effects.effects.map(effect => effect.key)
};

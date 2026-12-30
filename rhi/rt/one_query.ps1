# The shaders whose rays share one RayQuery (rt_common.hlsli, RT_QUERY), by the header they are built into: the options dxc gets
# for one of them. A shader that traces nothing must not be in here: dxc refuses a query nobody uses.
function OneQuery([string]$header)
{
    if ($header -match '^rt_(gi_trace|gi_trace_lean|refl_trace_lean|shadow|lights_trace|lights_walls|refl_trace|refl_water|restir_sample|restir_spatial|cache_update)_cs\.h$') { '-D'; 'RT_ONE_QUERY' }
    if ($header -match '_lean_cs\.h$') { '-D'; 'RT_LEAN' }
}

#pragma once

#include "pch.hpp"

#include "object.hpp"
#include "mesh.hpp"
#include "material.hpp"
#include "render_types.hpp"
#include "math_types.hpp"

namespace lucus
{
    class render_object : public object
    {
        friend class renderer;

        public:
            void setMesh(mesh* mesh) { _mesh.reset(mesh); }
            mesh* getMesh() const { return _mesh.get(); }

            void setMaterialInstance(material_instance* instance);
            material_instance* getMaterialInstance() const { return _materialInstance.get(); }

            void setMaterial(material* mat) { setMaterialInstance(mat ? mat->getRootInstance() : nullptr); }
            material* getMaterial() const { return _material.get(); }

            const transform& getTransform() const { return _transform; }
            void setTransform(const transform& t) { _transform = t; }

            const glm::vec3& getPosition() const { return _transform.position; }
            void setPosition(const glm::vec3& position) { _transform.position = position; }

            const glm::quat& getRotation() const { return _transform.rotation; }
            void setRotation(const glm::quat& rotation) { _transform.rotation = rotation; }
            void setRotationEuler(const glm::vec3& eulerAngles) { _transform.rotation = glm::quat(glm::radians(eulerAngles)); }

            const glm::vec3& getScale() const { return _transform.scale; }
            void setScale(const glm::vec3& scale) { _transform.scale = scale; }

            bool getCastShadow() const { return bCastShadow; }
            void setCastShadow(bool bValue) { bCastShadow = bValue; }

        protected:
            const uniform_buffer_handle& getHandle() const { return _handle; }
            void setHandle(const uniform_buffer_handle& handle) { _handle = handle; }
            const uniform_buffer_allocation& getLastAllocation() const { return _lastAllocation; }
            void setLastAllocation(const uniform_buffer_allocation& alloc) { _lastAllocation = alloc; }

        private:
            intrusive_ptr<mesh> _mesh;
            intrusive_ptr<material_instance> _materialInstance;
            // root instance does not keep its material alive
            intrusive_ptr<material> _material;

            transform _transform;

            bool bCastShadow = true;

            uniform_buffer_handle _handle;
            uniform_buffer_allocation _lastAllocation;
    };
}